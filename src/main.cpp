/*
 * ================================================================
 *  SensAI Technologies v3.0
 *  Esteira Transportadora Inteligente com IA Preditiva
 *  Firmware ESP32 DevKit v1 | PlatformIO + Arduino Framework
 *  Comunicação: WebSocket Bidirecional + MQTT (HiveMQ)
 *  Interface: Servida via LittleFS (HTML/CSS/JS separados)
 * ================================================================
 */

#include <Arduino.h>
#include <WiFi.h>
#include <ESPAsyncWebServer.h>
#include <AsyncTCP.h>
#include <LittleFS.h>
#include <FS.h>
#include <SPI.h>
#include <MFRC522.h>
#include <Wire.h>
#include <Adafruit_BMP280.h>
#include <LiquidCrystal_I2C.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>

// ================================================================
//  DEFINIÇÕES DE PINAGEM
// ================================================================

// --- Botões (Entradas com Pull-Down físico na placa — INPUT) ---
#define BT_1  35   // Comando LIGAR esteira
#define BT_2  32   // Comando DESLIGAR esteira
#define BT_3  27   // BOTÃO DE EMERGÊNCIA CRÍTICA
#define BT_4  25   // Função Auxiliar (Injetar Sobrecarga Demo)
#define BT_5  26   // Função Auxiliar (Redefinir Contador)

// --- LEDs de Status (Saídas — OUTPUT) ---
#define LED_1 19   // Verde  — Esteira em Operação Normal
#define LED_2 18   // Vermelho — Esteira Desligada/Standby
#define LED_3  5   // Vermelho — Alerta de Emergência (pisca via millis)
#define LED_4  4   // Amarelo — Intervenção IA / Redução de Potência
#define LED_5  2   // LED Interno — Indicador de Conexão Wi-Fi

// --- Entradas Analógicas ---
#define PIN_LDR 34  // Sensor de Contagem de Produtos (transição de luz)
#define PIN_POT 33  // Simulador de Peso/Carga (0 a 4095)

// --- RFID MFRC522 via HSPI (evita conflito com LEDs nos pinos VSPI) ---
#define HSPI_SCLK 14
#define HSPI_MISO 12
#define HSPI_MOSI 13
#define RFID_SS   15
#define RFID_RST  16

// ================================================================
//  CONSTANTES DE CONFIGURAÇÃO
// ================================================================

// --- Rede Wi-Fi (definida em include/secrets.h — copie de secrets.example.h) ---
#include "secrets.h"
const char* WIFI_SSID     = SECRET_WIFI_SSID;
const char* WIFI_PASSWORD = SECRET_WIFI_PASSWORD;

// --- Broker MQTT (HiveMQ Cloud Público) ---
const char* MQTT_SERVER           = "broker.hivemq.com";
const int   MQTT_PORT             = 1883;
const char* MQTT_TOPICO_TELEMETRIA = "sensai/esteira/telemetria";
const char* MQTT_TOPICO_COMANDOS   = "sensai/esteira/comandos";

// --- UID RFID Autorizada ---
const char* UID_AUTORIZADA = "69E2B406";

// --- Parâmetros de Simulação Industrial ---
const float RPM_NOMINAL       = 1750.0;  // Velocidade máxima sem carga
const float TEMP_CRITICA      = 50.0;    // Limiar de alerta de temperatura (°C)
const int   LIMIAR_LDR        = 1000;    // Valor abaixo do qual o LDR detecta objeto
const int   CARGA_SEGURANCA   = 40;      // % máximo em modo segurança da IA
const int   DEBOUNCE_LDR_MS   = 300;     // Debounce do sensor LDR (ms)
const int   DEBOUNCE_BOTAO_MS = 50;      // Debounce dos botões físicos (ms)

// ================================================================
//  MÁQUINA DE ESTADOS DO SISTEMA
// ================================================================
enum EstadoSistema {
    BLOQUEADO,       // Sistema travado, aguardando RFID
    PRONTO,          // RFID autorizado, aguardando comando
    LIGADA,          // Esteira em operação normal
    DESLIGADA,       // Esteira parada (autorização mantida)
    EMERGENCIA,      // Parada de emergência (autorização revogada)
    MODO_SEGURANCA   // Intervenção da IA ativa (carga limitada)
};

EstadoSistema estadoAtual = BLOQUEADO;

// ================================================================
//  VARIÁVEIS GLOBAIS
// ================================================================

// --- Simulação do Gêmeo Digital ---
float temperaturaAmbiente   = 24.0;   // Leitura real do BMP280
float temperaturaConjunto   = 24.0;   // Temperatura calculada (ambiente + atrito)
float calorDinamico         = 0.0;    // Calor acumulado pela simulação
float rpmAtual              = 0.0;    // Rotação atual calculada
int   cargaAtual            = 0;      // Carga/peso em porcentagem
int   totalProdutos         = 0;      // Contador de produtos
bool  ldrBloqueado          = false;  // Estado anterior do LDR
unsigned long ultimoDebounce = 0;     // Debounce do LDR

// --- Injeção de Falhas (Modo Demonstração) ---
bool  injecaoSobrecargaAtiva   = false;
unsigned long fimInjecaoSobrecarga = 0;

// --- RFID ---
bool   sistemaAutorizado = false;
String ultimaUidLida     = "NENHUMA";

// --- Strings do LCD (sincronizadas com WebSocket) ---
String lcdLinha1 = "    SensAI      ";
String lcdLinha2 = " Technologies   ";

// --- Temporização ---
unsigned long ultimaTelemetria     = 0;
unsigned long ultimoTickSimulacao  = 0;
unsigned long ultimoLcdUpdate      = 0;
unsigned long ultimoMqttReconnect  = 0;
unsigned long ultimoPiscaLed3      = 0;
bool led3Estado = false;

// ================================================================
//  ESTRUTURA PARA DEBOUNCE DE BOTÕES
// ================================================================
struct Botao {
    int pino;
    bool estadoAtual;
    bool estadoAnterior;
    unsigned long ultimoDebounce;
};

Botao botao1 = {BT_1, false, false, 0};
Botao botao2 = {BT_2, false, false, 0};
Botao botao3 = {BT_3, false, false, 0};
Botao botao4 = {BT_4, false, false, 0};
Botao botao5 = {BT_5, false, false, 0};

// ================================================================
//  INSTÂNCIAS DE OBJETOS
// ================================================================
LiquidCrystal_I2C lcd(0x27, 16, 2);   // LCD 16x02 — endereço 0x27
Adafruit_BMP280   bmp;                  // Sensor de temperatura I2C
bool bmpDisponivel = false;
MFRC522 mfrc522(RFID_SS, RFID_RST);   // Leitor RFID SPI

AsyncWebServer servidor(80);            // Servidor HTTP assíncrono
AsyncWebSocket ws("/ws");               // WebSocket no caminho /ws

WiFiClient    espClient;
PubSubClient  mqttClient(espClient);    // Cliente MQTT

// ================================================================
//  DECLARAÇÕES ANTECIPADAS
// ================================================================
String estadoParaString(EstadoSistema estado);
void   processarComando(String cmd);
bool   verificarBotao(Botao &btn);
void   animacaoInicializacao();
void   configurarWifi();
void   reconectarMqtt();
void   callbackMqtt(char* topic, byte* payload, unsigned int length);
void   enviarTelemetria();
void   atualizarLeds();
void   atualizarLcd();
void   atualizarSimulacao();
void   verificarLdr();
void   verificarRfid();
void   lerBotoesFisicos();
void   eventoWebSocket(AsyncWebSocket *server, AsyncWebSocketClient *client,
                       AwsEventType type, void *arg, uint8_t *data, size_t len);
String montarJsonTelemetria();

// ================================================================
//  HANDLER DO WEBSOCKET
// ================================================================
void eventoWebSocket(AsyncWebSocket *server, AsyncWebSocketClient *client,
                     AwsEventType type, void *arg, uint8_t *data, size_t len) {
    switch (type) {
        case WS_EVT_CONNECT:
            Serial.printf("[SENSAI WS] Cliente #%u conectado de %s\n",
                          client->id(), client->remoteIP().toString().c_str());
            // Enviar estado atual imediatamente ao novo cliente
            client->text(montarJsonTelemetria());
            break;

        case WS_EVT_DISCONNECT:
            Serial.printf("[SENSAI WS] Cliente #%u desconectado\n", client->id());
            break;

        case WS_EVT_DATA: {
            AwsFrameInfo *info = (AwsFrameInfo*)arg;
            if (info->final && info->index == 0 && info->len == len
                && info->opcode == WS_TEXT) {
                data[len] = 0; // Terminar string com null
                String comando = String((char*)data);
                comando.trim();
                Serial.printf("[SENSAI WS] Comando recebido: %s\n", comando.c_str());
                processarComando(comando);
                // Enviar estado atualizado para todos os clientes
                ws.textAll(montarJsonTelemetria());
            }
            break;
        }

        case WS_EVT_PONG:
        case WS_EVT_ERROR:
            break;
    }
}

// ================================================================
//  MONTAGEM DO JSON DE TELEMETRIA
// ================================================================
String montarJsonTelemetria() {
    JsonDocument doc;

    // Converter estado para string legível
    String statusStr;
    switch (estadoAtual) {
        case BLOQUEADO:      statusStr = "bloqueado";      break;
        case PRONTO:         statusStr = "pronto";         break;
        case LIGADA:         statusStr = "ligada";         break;
        case DESLIGADA:      statusStr = "desligada";      break;
        case EMERGENCIA:     statusStr = "emergencia";     break;
        case MODO_SEGURANCA: statusStr = "modo_seguranca"; break;
        default:             statusStr = "desconhecido";   break;
    }

    doc["status_esteira"]  = statusStr;
    doc["autorizado"]      = sistemaAutorizado;
    doc["carga"]           = cargaAtual;
    doc["temperatura"]     = round(temperaturaConjunto * 10.0) / 10.0;
    doc["rpm"]             = (int)rpmAtual;
    doc["produtos"]        = totalProdutos;
    doc["led1"]            = (digitalRead(LED_1) == HIGH);
    doc["led2"]            = (digitalRead(LED_2) == HIGH);
    doc["led3"]            = (digitalRead(LED_3) == HIGH);
    doc["led4"]            = (digitalRead(LED_4) == HIGH);
    doc["lcd_linha1"]      = lcdLinha1;
    doc["lcd_linha2"]      = lcdLinha2;
    doc["temp_ambiente"]   = round(temperaturaAmbiente * 10.0) / 10.0;
    doc["ldr_bruto"]       = analogRead(PIN_LDR);

    String saida;
    serializeJson(doc, saida);
    return saida;
}

// ================================================================
//  PROCESSAMENTO DE COMANDOS (WebSocket + MQTT + Botões)
// ================================================================
void processarComando(String cmd) {
    cmd.trim();
    cmd.toUpperCase();
    Serial.printf("[SENSAI CMD] Processando comando: %s\n", cmd.c_str());

    if (cmd == "LIGAR") {
        // Só funciona se o sistema estiver liberado via RFID
        if (sistemaAutorizado &&
            (estadoAtual == PRONTO || estadoAtual == DESLIGADA || estadoAtual == MODO_SEGURANCA)) {
            estadoAtual = LIGADA;
            Serial.println("[SENSAI] Esteira LIGADA com sucesso.");
        } else {
            Serial.println("[SENSAI] Comando LIGAR rejeitado — sistema nao autorizado ou estado invalido.");
        }
    }
    else if (cmd == "DESLIGAR") {
        if (estadoAtual == LIGADA || estadoAtual == MODO_SEGURANCA) {
            estadoAtual = DESLIGADA;
            Serial.println("[SENSAI] Esteira DESLIGADA.");
        }
    }
    else if (cmd == "EMERGENCIA") {
        // Emergência é SEMPRE processada, independentemente do estado
        estadoAtual = EMERGENCIA;
        sistemaAutorizado = false; // Reseta autorização RFID
        digitalWrite(LED_4, LOW);  // Desliga LED IA
        Serial.println("[SENSAI] EMERGENCIA CRITICA ACIONADA! Autorizacao RFID revogada.");
    }
    else if (cmd == "REDUZIR_POTENCIA") {
        // Comando vindo da IA — malha fechada
        if (estadoAtual == LIGADA) {
            estadoAtual = MODO_SEGURANCA;
            Serial.println("[SENSAI IA] Intervencao autonoma: MODO DE SEGURANCA ativado. Carga limitada.");
        }
    }
    else if (cmd == "SIMULAR_SOBRECARGA") {
        // Modo demonstração — injeta sobrecarga por 30 segundos
        injecaoSobrecargaAtiva = true;
        fimInjecaoSobrecarga = millis() + 30000;
        Serial.println("[SENSAI DEMO] Injecao de sobrecarga severa ativada (30 segundos).");
    }
    else if (cmd == "RFID_SIMULAR") {
        // Simula leitura de RFID autorizada via Dashboard (para demonstração)
        if (estadoAtual == BLOQUEADO || estadoAtual == EMERGENCIA) {
            sistemaAutorizado = true;
            ultimaUidLida = "WEB_SIMULADO";
            estadoAtual = PRONTO;
            digitalWrite(LED_4, HIGH);
            delay(150);
            digitalWrite(LED_4, LOW);
            Serial.println("[SENSAI] Acesso liberado via Dashboard (RFID simulado).");
        }
    }
    else if (cmd == "REDEFINIR_CONTADOR") {
        totalProdutos = 0;
        Serial.println("[SENSAI] Contador de produtos zerado.");
    }
}

// ================================================================
//  VERIFICAÇÃO DE BOTÃO COM DEBOUNCE
// ================================================================
bool verificarBotao(Botao &btn) {
    bool leitura = (digitalRead(btn.pino) == HIGH);
    if (leitura != btn.estadoAnterior) {
        btn.ultimoDebounce = millis();
    }
    btn.estadoAnterior = leitura;
    if ((millis() - btn.ultimoDebounce) > DEBOUNCE_BOTAO_MS) {
        if (leitura != btn.estadoAtual) {
            btn.estadoAtual = leitura;
            return btn.estadoAtual; // Retorna true no momento da pressão
        }
    }
    return false;
}

// ================================================================
//  ANIMAÇÃO DE INICIALIZAÇÃO NO LCD
// ================================================================
void animacaoInicializacao() {
    lcd.clear();
    lcd.setCursor(0, 0);
    lcd.print("    SensAI      ");
    lcd.setCursor(0, 1);
    lcd.print(" Technologies   ");
    delay(3000);

    // Transição suave para tela de bloqueio
    lcd.clear();
    lcd.setCursor(0, 0);
    lcd.print("APROXIME A TAG  ");
    lcd.setCursor(0, 1);
    lcd.print("Status: BLOQUEADO");

    // Atualizar strings globais
    lcdLinha1 = "APROXIME A TAG  ";
    lcdLinha2 = "Status: BLOQUEADO";
}

// ================================================================
//  CONFIGURAÇÃO DA REDE WI-FI
// ================================================================
void configurarWifi() {
    Serial.printf("[SENSAI] Conectando a rede: %s\n", WIFI_SSID);
    lcd.clear();
    lcd.setCursor(0, 0);
    lcd.print("Conectando WiFi ");
    lcd.setCursor(0, 1);
    lcd.print("Aguarde...      ");

    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

    int tentativas = 0;
    while (WiFi.status() != WL_CONNECTED && tentativas < 30) {
        delay(500);
        Serial.print(".");
        tentativas++;
        // LED interno pisca durante tentativa de conexão
        digitalWrite(LED_5, tentativas % 2);
    }

    lcd.clear();
    if (WiFi.status() == WL_CONNECTED) {
        Serial.printf("\n[SENSAI] Wi-Fi conectado com sucesso!\n");
        Serial.printf("[SENSAI] Endereco IP: %s\n", WiFi.localIP().toString().c_str());
        lcd.setCursor(0, 0);
        lcd.print("WiFi Conectado! ");
        lcd.setCursor(0, 1);
        lcd.print(WiFi.localIP().toString());
        digitalWrite(LED_5, HIGH);
        delay(4000);
    }  else {
        Serial.printf("\n[SENSAI] Falha no Wi-Fi. Status: %d\n", WiFi.status());
        // 1 = rede nao encontrada | 4 = falha (senha errada) | 6 = desconectado
        Serial.println("[SENSAI] Redes que o ESP32 enxerga:");
        int n = WiFi.scanNetworks();
        for (int i = 0; i < n; i++) {
            Serial.printf("  %s  (sinal %d dBm)\n", WiFi.SSID(i).c_str(), WiFi.RSSI(i));
        }
        lcd.setCursor(0, 0);
        lcd.print("Sem WiFi        ");
        lcd.setCursor(0, 1);
        lcd.print("Modo Offline    ");
        delay(2000);
    }
}

// ================================================================
//  RECONEXÃO MQTT
// ================================================================
void reconectarMqtt() {
    if (WiFi.status() != WL_CONNECTED) return;
    if (millis() - ultimoMqttReconnect < 5000) return;
    ultimoMqttReconnect = millis();

    String clientId = "sensai_" + String(random(0xFFFF), HEX);
    Serial.printf("[SENSAI] Conectando ao MQTT... ClientID: %s\n", clientId.c_str());

    if (mqttClient.connect(clientId.c_str())) {
        Serial.println("[SENSAI] MQTT conectado ao broker HiveMQ.");
        mqttClient.subscribe(MQTT_TOPICO_COMANDOS);
    } else {
        Serial.printf("[SENSAI] Falha MQTT, codigo erro: %d\n", mqttClient.state());
    }
}

// ================================================================
//  CALLBACK MQTT (Recepção de Comandos)
// ================================================================
void callbackMqtt(char* topic, byte* payload, unsigned int length) {
    String mensagem = "";
    for (unsigned int i = 0; i < length; i++) {
        mensagem += (char)payload[i];
    }
    Serial.printf("[SENSAI MQTT] Topico: %s | Mensagem: %s\n", topic, mensagem.c_str());

    if (String(topic) == MQTT_TOPICO_COMANDOS) {
        processarComando(mensagem);
        // Notificar clientes WebSocket sobre a mudança
        ws.textAll(montarJsonTelemetria());
    }
}

// ================================================================
//  ENVIO DE TELEMETRIA (WebSocket a cada 200ms, MQTT a cada 1.5s)
// ================================================================
void enviarTelemetria() {
    if (millis() - ultimaTelemetria < 200) return;
    ultimaTelemetria = millis();

    String json = montarJsonTelemetria();

    // Enviar via WebSocket para todos os clientes conectados
    if (ws.count() > 0) {
        ws.textAll(json);
    }

    // Publicar via MQTT com throttle para não sobrecarregar o broker
    static unsigned long ultimoMqttPublish = 0;
    if (mqttClient.connected() && (millis() - ultimoMqttPublish > 1500)) {
        ultimoMqttPublish = millis();
        mqttClient.publish(MQTT_TOPICO_TELEMETRIA, json.c_str());
    }
}

// ================================================================
//  ATUALIZAÇÃO DOS LEDS DE STATUS
// ================================================================
void atualizarLeds() {
    switch (estadoAtual) {
        case BLOQUEADO:
        case PRONTO:
        case DESLIGADA:
            digitalWrite(LED_1, LOW);   // Verde desligado
            digitalWrite(LED_2, HIGH);  // Vermelho standby ligado
            digitalWrite(LED_3, LOW);   // Emergência desligado
            digitalWrite(LED_4, LOW);   // IA desligado
            break;

        case LIGADA:
            digitalWrite(LED_1, HIGH);  // Verde operação ligado
            digitalWrite(LED_2, LOW);   // Vermelho desligado
            digitalWrite(LED_3, LOW);   // Emergência desligado
            digitalWrite(LED_4, LOW);   // IA desligado
            break;

        case EMERGENCIA:
            digitalWrite(LED_1, LOW);   // Verde desligado
            digitalWrite(LED_2, LOW);   // Vermelho desligado
            digitalWrite(LED_4, LOW);   // IA desligado
            // LED_3 pisca intermitentemente via millis()
            if (millis() - ultimoPiscaLed3 > 300) {
                ultimoPiscaLed3 = millis();
                led3Estado = !led3Estado;
                digitalWrite(LED_3, led3Estado ? HIGH : LOW);
            }
            break;

        case MODO_SEGURANCA:
            digitalWrite(LED_1, LOW);   // Verde desligado
            digitalWrite(LED_2, LOW);   // Vermelho desligado
            digitalWrite(LED_3, LOW);   // Emergência desligado
            digitalWrite(LED_4, HIGH);  // Amarelo IA ligado forte
            break;
    }

    // LED_5 — Indicador de conexão Wi-Fi
    if (WiFi.status() == WL_CONNECTED) {
        digitalWrite(LED_5, HIGH);
    } else {
        // Pisca quando desconectado
        digitalWrite(LED_5, (millis() / 500) % 2 == 0 ? HIGH : LOW);
    }
}

// ================================================================
//  ATUALIZAÇÃO DO DISPLAY LCD 16x02
// ================================================================
void atualizarLcd() {
    if (millis() - ultimoLcdUpdate < 500) return;
    ultimoLcdUpdate = millis();

    String l1 = "";
    String l2 = "";
    bool alternar = (millis() / 1000) % 2 == 0; // Alterna a cada segundo

    switch (estadoAtual) {
        case BLOQUEADO:
            l1 = "APROXIME A TAG  ";
            l2 = "Status: BLOQUEADO";
            break;

        case PRONTO:
            l1 = "ESTEIRA PRONTA  ";
            l2 = "Aguardando BT_1 ";
            break;

        case DESLIGADA:
            l1 = "ESTEIRA PARADA  ";
            l2 = "Pressione BT_1  ";
            break;

        case LIGADA:
            // Verificar alertas prioritários
            if (temperaturaConjunto > TEMP_CRITICA) {
                // Alerta de calor crítico — alterna entre duas mensagens
                if (alternar) {
                    l1 = "ALERTA: CALOR   ";
                    l2 = "CRITICO!        ";
                } else {
                    l1 = "ACIONE          ";
                    l2 = "EMERGENCIA      ";
                }
            } else if (rpmAtual < 100 && cargaAtual > 90) {
                // Alerta de esteira travada
                l1 = "ALERTA: TRAVADO ";
                l2 = "Carga Excessiva ";
            } else {
                // Operação normal — exibe RPM e temperatura
                l1 = "SensAI - LIGADA ";
                String dados = "R:" + String((int)rpmAtual) + " T:" + String(temperaturaConjunto, 1);
                while (dados.length() < 16) dados += " ";
                l2 = dados;
            }
            break;

        case EMERGENCIA:
            // Pisca intermitentemente entre duas mensagens
            if (alternar) {
                l1 = "EMERGENCIA ACT  ";
                l2 = "RE-AUTORIZE RFID";
            } else {
                l1 = "   PERIGO!!!    ";
                l2 = "SISTEMA PARADO  ";
            }
            break;

        case MODO_SEGURANCA:
            l1 = "INTERVENCAO IA! ";
            l2 = "MODO SEGURANCA  ";
            break;
    }

    // Garantir exatamente 16 caracteres por linha
    l1 = l1.substring(0, 16);
    l2 = l2.substring(0, 16);
    while (l1.length() < 16) l1 += " ";
    while (l2.length() < 16) l2 += " ";

    // Atualizar variáveis globais para sincronização via WebSocket
    lcdLinha1 = l1;
    lcdLinha2 = l2;

    // Escrever no LCD físico
    lcd.setCursor(0, 0);
    lcd.print(l1);
    lcd.setCursor(0, 1);
    lcd.print(l2);
}

// ================================================================
//  SIMULAÇÃO DE ESFORÇO INDUSTRIAL (GÊMEO DIGITAL)
// ================================================================
void atualizarSimulacao() {
    // --- Ler Potenciômetro (Simulador de Peso/Carga) ---
    int valorPot = analogRead(PIN_POT);
    int cargaBruta = map(valorPot, 0, 4095, 0, 100);

    // --- Verificar Injeção de Sobrecarga (Modo Demonstração) ---
    if (injecaoSobrecargaAtiva) {
        if (millis() > fimInjecaoSobrecarga) {
            injecaoSobrecargaAtiva = false;
            Serial.println("[SENSAI DEMO] Injecao de sobrecarga encerrada.");
        } else {
            cargaBruta = 96; // Forçar carga extrema para demonstração
        }
    }

    // --- Aplicar Limitação do Modo Segurança da IA ---
    if (estadoAtual == MODO_SEGURANCA) {
        cargaAtual = min(cargaBruta, CARGA_SEGURANCA);
    } else {
        cargaAtual = cargaBruta;
    }

    // --- Cálculo de RPM (Inversamente proporcional à carga) ---
    if (estadoAtual == LIGADA || estadoAtual == MODO_SEGURANCA) {
        // RPM diminui conforme a carga aumenta
        rpmAtual = RPM_NOMINAL * (1.0 - (cargaAtual / 100.0) * 0.95);

        // Se carga > 95%, esteira travou — RPM próximo de zero
        if (cargaAtual > 95) {
            rpmAtual = (float)random(0, 25);
        }
        if (rpmAtual < 0) rpmAtual = 0;
    } else {
        rpmAtual = 0.0;
    }

    // --- Leitura de Temperatura Real (BMP280) ---
    float leituraAmbiente = 24.0;
    if (bmpDisponivel) {
        leituraAmbiente = bmp.readTemperature();
        if (isnan(leituraAmbiente) || leituraAmbiente < -20.0 || leituraAmbiente > 65.0) {
            leituraAmbiente = 24.0; // Fallback se leitura inválida
        }
    }
    temperaturaAmbiente = leituraAmbiente;

    // --- Cálculo de Temperatura do Conjunto (Simulação de Atrito) ---
    if (estadoAtual == LIGADA || estadoAtual == MODO_SEGURANCA) {
        float calorBase = cargaAtual * 0.15; // Calor proporcional à carga

        if (cargaAtual > 80) {
            // Rampa de subida artificial — simula atrito severo
            // nas polias e motores, elevando para faixa 48-55°C
            calorDinamico += 0.35;
            if (calorDinamico > 30.0) calorDinamico = 30.0;
        } else {
            // Acompanhar calor base proporcionalmente
            if (calorDinamico < calorBase) {
                calorDinamico += 0.08;
                if (calorDinamico > calorBase) calorDinamico = calorBase;
            } else if (calorDinamico > calorBase) {
                calorDinamico -= 0.12;
                if (calorDinamico < calorBase) calorDinamico = calorBase;
            }
        }
    } else {
        // Resfriamento natural quando esteira desligada
        if (calorDinamico > 0.0) {
            calorDinamico -= 0.2;
            if (calorDinamico < 0.0) calorDinamico = 0.0;
        }
    }

    // Temperatura final = ambiente + calor acumulado
    temperaturaConjunto = temperaturaAmbiente + calorDinamico;
}

// ================================================================
//  CONTADOR DE PRODUTOS VIA LDR (COM DEBOUNCE TEMPORAL)
// ================================================================
void verificarLdr() {
    int valorLdr = analogRead(PIN_LDR);

    if (valorLdr < LIMIAR_LDR) {
        // Objeto obstruindo a luz — possível produto
        if (!ldrBloqueado && (millis() - ultimoDebounce > DEBOUNCE_LDR_MS)) {
            ldrBloqueado = true;
            ultimoDebounce = millis();

            // Só contabiliza se a esteira estiver em operação
            if (estadoAtual == LIGADA || estadoAtual == MODO_SEGURANCA) {
                totalProdutos++;
                Serial.printf("[SENSAI LDR] Produto detectado! Total: %d\n", totalProdutos);
                // Atualização imediata via WebSocket
                if (ws.count() > 0) {
                    ws.textAll(montarJsonTelemetria());
                }
            }
        }
    } else {
        // Luz restaurada — preparar para próxima detecção
        if (ldrBloqueado && (millis() - ultimoDebounce > 200)) {
            ldrBloqueado = false;
        }
    }
}

// ================================================================
//  VERIFICAÇÃO DO LEITOR RFID
// ================================================================
void verificarRfid() {
    if (!mfrc522.PICC_IsNewCardPresent()) return;
    if (!mfrc522.PICC_ReadCardSerial()) return;

    // Montar UID hexadecimal
    String uid = "";
    for (byte i = 0; i < mfrc522.uid.size; i++) {
        if (mfrc522.uid.uidByte[i] < 0x10) uid += "0";
        uid += String(mfrc522.uid.uidByte[i], HEX);
    }
    uid.toUpperCase();

    // Liberar comunicação com o cartão
    mfrc522.PICC_HaltA();
    mfrc522.PCD_StopCrypto1();

    Serial.printf("[SENSAI RFID] Tag lida: %s\n", uid.c_str());
    ultimaUidLida = uid;

    // Verificar se é a UID autorizada
    if (uid != UID_AUTORIZADA) {
        Serial.println("[SENSAI RFID] ACESSO NEGADO — UID nao autorizada.");
        // Feedback visual: LED_3 pisca 3 vezes rapidamente
        for (int i = 0; i < 3; i++) {
            digitalWrite(LED_3, HIGH); delay(120);
            digitalWrite(LED_3, LOW);  delay(120);
        }
        return;
    }

    // UID autorizada — desbloquear sistema
    sistemaAutorizado = true;
    Serial.println("[SENSAI RFID] ACESSO AUTORIZADO! Sistema desbloqueado com sucesso.");

    if (estadoAtual == BLOQUEADO || estadoAtual == EMERGENCIA) {
        estadoAtual = PRONTO;
        // Feedback visual: LED_4 flash confirmação
        digitalWrite(LED_4, HIGH);
        delay(200);
        digitalWrite(LED_4, LOW);
    }

    // Notificar clientes WebSocket
    if (ws.count() > 0) {
        ws.textAll(montarJsonTelemetria());
    }
}

// ================================================================
//  LEITURA DOS BOTÕES FÍSICOS
// ================================================================
void lerBotoesFisicos() {
    // BT_3 — Emergência sempre tem prioridade máxima
    if (verificarBotao(botao3)) {
        processarComando("EMERGENCIA");
        if (ws.count() > 0) ws.textAll(montarJsonTelemetria());
        return;
    }

    // Demais botões só funcionam se o sistema estiver autorizado
    if (!sistemaAutorizado) return;

    if (verificarBotao(botao1)) {
        processarComando("LIGAR");
        if (ws.count() > 0) ws.textAll(montarJsonTelemetria());
    }
    if (verificarBotao(botao2)) {
        processarComando("DESLIGAR");
        if (ws.count() > 0) ws.textAll(montarJsonTelemetria());
    }
    if (verificarBotao(botao4)) {
        // Função auxiliar — injetar sobrecarga para demonstração
        processarComando("SIMULAR_SOBRECARGA");
        if (ws.count() > 0) ws.textAll(montarJsonTelemetria());
    }
    if (verificarBotao(botao5)) {
        // Função auxiliar — redefinir contador
        processarComando("REDEFINIR_CONTADOR");
        if (ws.count() > 0) ws.textAll(montarJsonTelemetria());
    }
}

// ================================================================
//  CONVERSÃO DE ESTADO PARA STRING
// ================================================================
String estadoParaString(EstadoSistema estado) {
    switch (estado) {
        case BLOQUEADO:      return "BLOQUEADO";
        case PRONTO:         return "PRONTO";
        case LIGADA:         return "LIGADA";
        case DESLIGADA:      return "DESLIGADA";
        case EMERGENCIA:     return "EMERGENCIA";
        case MODO_SEGURANCA: return "MODO_SEGURANCA";
        default:             return "DESCONHECIDO";
    }
}

// ================================================================
//  SETUP — INICIALIZAÇÃO DO SISTEMA
// ================================================================
void setup() {
    Serial.begin(115200);
    delay(100);
    Serial.println("\n============================================");
    Serial.println("  SensAI Technologies v3.0");
    Serial.println("  Esteira Transportadora Inteligente");
    Serial.println("  ESP32 | WebSocket + LittleFS + MQTT");
    Serial.println("============================================\n");

    // --- Configurar Pinos de Entrada (Botões com Pull-Down físico) ---
    pinMode(BT_1, INPUT);
    pinMode(BT_2, INPUT);
    pinMode(BT_3, INPUT);
    pinMode(BT_4, INPUT);
    pinMode(BT_5, INPUT);

    // --- Configurar Pinos de Saída (LEDs) ---
    pinMode(LED_1, OUTPUT);
    pinMode(LED_2, OUTPUT);
    pinMode(LED_3, OUTPUT);
    pinMode(LED_4, OUTPUT);
    pinMode(LED_5, OUTPUT);

    // Estado inicial: Standby (LED_2 vermelho ligado)
    digitalWrite(LED_1, LOW);
    digitalWrite(LED_2, HIGH);
    digitalWrite(LED_3, LOW);
    digitalWrite(LED_4, LOW);
    digitalWrite(LED_5, LOW);

    // --- Inicializar Barramento I2C ---
    Wire.begin(21, 22); // SDA=21, SCL=22 (padrão ESP32)

    // --- Inicializar Display LCD 16x02 ---
    lcd.init();
    lcd.backlight();
    animacaoInicializacao();
    Serial.println("[SENSAI] Display LCD 16x02 inicializado.");

    // --- Inicializar Sensor BMP280 ---
    if (bmp.begin(0x76)) {
        bmpDisponivel = true;
        Serial.println("[SENSAI] Sensor BMP280 encontrado no endereco 0x76.");
    } else if (bmp.begin(0x77)) {
        bmpDisponivel = true;
        Serial.println("[SENSAI] Sensor BMP280 encontrado no endereco 0x77.");
    } else {
        Serial.println("[SENSAI] BMP280 nao encontrado. Usando temperatura fallback (24C).");
    }

    // --- Inicializar RFID MFRC522 via HSPI ---
    // Usando pinos HSPI (14, 12, 13) para evitar conflito com LEDs nos pinos VSPI (18, 19)
    SPI.begin(HSPI_SCLK, HSPI_MISO, HSPI_MOSI, RFID_SS);
    mfrc522.PCD_Init();
    delay(50);
    Serial.printf("[SENSAI] Leitor RFID MFRC522 iniciado (HSPI). UID autorizada: %s\n", UID_AUTORIZADA);

    // --- Inicializar Sistema de Arquivos LittleFS ---
    if (!LittleFS.begin(true)) {
        Serial.println("[SENSAI] ERRO CRITICO: Falha ao montar LittleFS!");
        Serial.println("[SENSAI] Verifique se os arquivos foram enviados com 'Upload Filesystem Image'.");
    } else {
        Serial.println("[SENSAI] LittleFS montado com sucesso.");
        // Listar arquivos disponíveis
        File root = LittleFS.open("/");
        File arquivo = root.openNextFile();
        while (arquivo) {
            Serial.printf("[SENSAI FS] Arquivo: %s (%d bytes)\n", arquivo.name(), arquivo.size());
            arquivo = root.openNextFile();
        }
    }

    // --- Configurar Rede Wi-Fi ---
    configurarWifi();

    // --- Configurar WebSocket ---
    ws.onEvent(eventoWebSocket);
    servidor.addHandler(&ws);

    // --- Servir Arquivos Estáticos do LittleFS ---
    servidor.serveStatic("/", LittleFS, "/").setDefaultFile("index.html");

    // --- Rota para requisições não encontradas ---
    servidor.onNotFound([](AsyncWebServerRequest *request) {
        request->send(404, "text/plain", "SensAI Technologies — Recurso nao encontrado (404).");
    });

    // --- Iniciar Servidor HTTP Assíncrono ---
    servidor.begin();
    Serial.println("[SENSAI] Servidor HTTP + WebSocket iniciado na porta 80.");
    Serial.printf("[SENSAI] Dashboard: http://%s\n", WiFi.localIP().toString().c_str());

    // --- Configurar Cliente MQTT ---
    mqttClient.setServer(MQTT_SERVER, MQTT_PORT);
    mqttClient.setCallback(callbackMqtt);
    mqttClient.setBufferSize(512); // Buffer maior para JSON de telemetria

    // --- Mensagem Final de Inicialização ---
    Serial.println("[SENSAI] Sistema BLOQUEADO. Aproxime a tag RFID autorizada para desbloquear.");
    Serial.println("[SENSAI] Inicializacao completa. Entrando no loop principal.\n");

    ultimoTickSimulacao = millis();
}

// ================================================================
//  LOOP PRINCIPAL
// ================================================================
void loop() {
    // --- Limpar clientes WebSocket desconectados ---
    ws.cleanupClients();

    // --- Reconexão Automática Wi-Fi ---
    if (WiFi.status() != WL_CONNECTED) {
        static unsigned long ultimaReconexaoWifi = 0;
        if (millis() - ultimaReconexaoWifi > 15000) {
            ultimaReconexaoWifi = millis();
            Serial.println("[SENSAI] Wi-Fi desconectado. Tentando reconectar...");
            WiFi.disconnect();
            WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
        }
    }

    // --- Gerenciamento MQTT ---
    if (WiFi.status() == WL_CONNECTED) {
        if (!mqttClient.connected()) {
            reconectarMqtt();
        } else {
            mqttClient.loop();
        }
    }

    // --- Verificar Leitor RFID ---
    verificarRfid();

    // --- Ler Botões Físicos ---
    lerBotoesFisicos();

    // --- Atualizar Simulação Industrial (a cada 100ms) ---
    if (millis() - ultimoTickSimulacao >= 100) {
        ultimoTickSimulacao = millis();
        atualizarSimulacao();
        verificarLdr();
        atualizarLeds();
    }

    // --- Atualizar Display LCD (a cada 500ms) ---
    atualizarLcd();

    // --- Enviar Telemetria (WebSocket 200ms / MQTT 1.5s) ---
    enviarTelemetria();
}