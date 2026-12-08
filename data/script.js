// SensAI Technologies - Lógica do Frontend e Integração OpenAI

// Elementos DOM
const dom = {
    wsIndicator: document.getElementById('ws-indicator'),
    wsText: document.getElementById('ws-text'),
    lcd1: document.getElementById('lcd-line1'),
    lcd2: document.getElementById('lcd-line2'),
    badgeEstado: document.getElementById('badge-estado'),
    beltContainer: document.getElementById('belt'),
    valProdutos: document.getElementById('val-produtos'),
    valRpm: document.getElementById('val-rpm'),
    valTemp: document.getElementById('val-temp'),
    valCarga: document.getElementById('val-carga'),
    gaugeTemp: document.getElementById('gauge-temp'),
    gaugeCarga: document.getElementById('gauge-carga'),
    alertBar: document.getElementById('alert-bar'),
    alertText: document.getElementById('alert-text'),

    // Botoes
    btnLigar: document.getElementById('btn-ligar'),
    btnDesligar: document.getElementById('btn-desligar'),
    btnEmergencia: document.getElementById('btn-emergencia'),
    btnSobrecarga: document.getElementById('btn-sobrecarga'),
    btnSimularRfid: document.getElementById('btn-simular-rfid'),

    // IA & Chat
    btnAiConfig: document.getElementById('btn-ai-config'),
    modalConfig: document.getElementById('modal-config'),
    btnCloseModal: document.getElementById('btn-close-modal'),
    btnSalvarConfig: document.getElementById('btn-salvar-config'),
    aiEndpoint: document.getElementById('ai-endpoint'),
    aiToken: document.getElementById('ai-token'),
    chatContainer: document.getElementById('chat-container'),
    chatInput: document.getElementById('chat-input'),
    btnEnviarChat: document.getElementById('btn-enviar-chat')
};

// Variáveis Globais
let ws;
let telemetriaAtual = {};
let totalProdutosAnterior = -1;
let iaTimer;

// Configurações Iniciais IA
const defaultEndpoint = dom.aiEndpoint.value;
const defaultToken = dom.aiToken.value;

// ==========================================
//  CONEXÃO WEBSOCKET
// ==========================================
function initWebSocket() {
    // Pegar o IP real se estiver rodando no servidor, ou localhost se for arquivo local
    const gateway = `ws://${window.location.hostname || '192.168.0.x'}/ws`;
    console.log('Conectando WebSocket a:', gateway);

    // Fallback pra teste local UI
    if (window.location.protocol === 'file:') {
        dom.wsText.innerText = "Modo Visual (Sem Conexão)";
        dom.wsIndicator.className = "indicator connected";
        // Simular comportamento de UI
        setInterval(() => {
            const tempSim = 24 + Math.random() * 2;
            atualizarInterface({
                status_esteira: 'bloqueado',
                temperatura: tempSim,
                carga: 0,
                rpm: 0,
                produtos: 0,
                lcd_linha1: "MODO VISUAL OFF",
                lcd_linha2: "ESP32 NÃO CONECT"
            });
        }, 2000);
        return;
    }

    ws = new WebSocket(gateway);

    ws.onopen = () => {
        dom.wsIndicator.className = "indicator connected";
        dom.wsText.innerText = "Conectado";
    };

    ws.onclose = () => {
        dom.wsIndicator.className = "indicator disconnected";
        dom.wsText.innerText = "Desconectado. Reconectando...";
        setTimeout(initWebSocket, 2000);
    };

    ws.onmessage = (event) => {
        try {
            const dados = JSON.parse(event.data);
            atualizarInterface(dados);
        } catch (e) {
            console.error("Erro no parse JSON", e);
        }
    };
}

// ==========================================
//  ATUALIZAÇÃO DA INTERFACE
// ==========================================
function atualizarInterface(dados) {
    telemetriaAtual = dados;

    // Atualizar LCD Clone
    dom.lcd1.innerText = dados.lcd_linha1 || "                ";
    dom.lcd2.innerText = dados.lcd_linha2 || "                ";

    // Atualizar Métricas Numéricas
    dom.valTemp.innerText = dados.temperatura ? dados.temperatura.toFixed(1) : "0.0";
    dom.valCarga.innerText = dados.carga || 0;
    dom.valRpm.innerText = dados.rpm || 0;
    dom.valProdutos.innerText = dados.produtos || 0;

    // Atualizar Gauges (Barras de progresso)
    // Temp normal: 20-55. Limite é 50
    let tempPct = ((dados.temperatura || 20) - 20) / 35 * 100;
    tempPct = Math.max(0, Math.min(100, tempPct));
    dom.gaugeTemp.style.width = tempPct + '%';

    dom.gaugeCarga.style.width = (dados.carga || 0) + '%';

    // Estado da Máquina (Badge e Animação)
    dom.badgeEstado.className = "badge";
    const status = dados.status_esteira || "";

    if (status === 'bloqueado') {
        dom.badgeEstado.classList.add('badge-locked');
        dom.badgeEstado.innerText = "BLOQUEADO";
        dom.beltContainer.classList.remove('moving');
        ocultarAlerta();
    }
    else if (status === 'pronto' || status === 'desligada') {
        dom.badgeEstado.classList.add(status === 'pronto' ? 'badge-ready' : 'badge-stopped');
        dom.badgeEstado.innerText = status === 'pronto' ? "PRONTO" : "PARADA";
        dom.beltContainer.classList.remove('moving');
        ocultarAlerta();
    }
    else if (status === 'ligada') {
        dom.badgeEstado.classList.add('badge-running');
        dom.badgeEstado.innerText = "LIGADA (NORMAL)";
        // Anima a esteira baseada no RPM
        if (dados.rpm > 50) dom.beltContainer.classList.add('moving');
        else dom.beltContainer.classList.remove('moving');

        // Alerta de Temperatura
        if (dados.temperatura >= 48) {
            mostrarAlerta("ALERTA TÉRMICO: Temperatura se aproximando de 50°C!", "warning");
        } else {
            ocultarAlerta();
        }
    }
    else if (status === 'emergencia') {
        dom.badgeEstado.classList.add('badge-emergency');
        dom.badgeEstado.innerText = "EMERGÊNCIA";
        dom.beltContainer.classList.remove('moving');
        mostrarAlerta("PARADA DE EMERGÊNCIA ACIONADA. Sistema travado. Requer aprovação via RFID.", "danger");
    }
    else if (status === 'modo_seguranca') {
        dom.badgeEstado.classList.add('badge-safety');
        dom.badgeEstado.innerText = "MODO SEGURANÇA IA";
        dom.beltContainer.classList.add('moving');
        mostrarAlerta("INTERVENÇÃO PREDITIVA AUTOMÁTICA DA IA ATIVADA. Potência reduzida para evitar danos físicos.", "warning");
    }

    // Disparar Animação de Nova Caixa quando contador sobe
    if (totalProdutosAnterior !== -1 && dados.produtos > totalProdutosAnterior) {
        instanciarCaixaAnimada();
    }
    totalProdutosAnterior = dados.produtos;
}

// ==========================================
//  EFEITOS VISUAIS
// ==========================================
function instanciarCaixaAnimada() {
    const caixa = document.createElement('div');
    caixa.className = 'product-box';
    dom.beltContainer.appendChild(caixa);

    // Remove o elemento após a animação (2s)
    setTimeout(() => {
        if (dom.beltContainer.contains(caixa)) {
            dom.beltContainer.removeChild(caixa);
        }
    }, 2000);
}

function mostrarAlerta(texto, tipo) {
    dom.alertBar.className = `alert-bar ${tipo}`;
    dom.alertText.innerText = texto;
}

function ocultarAlerta() {
    dom.alertBar.className = "alert-bar hidden";
}

// ==========================================
//  AÇÕES DOS BOTÕES (Envio via WS)
// ==========================================
function enviarComando(cmd) {
    if (ws && ws.readyState === WebSocket.OPEN) {
        ws.send(cmd);
        console.log("Comando enviado:", cmd);
    } else {
        console.warn("WebSocket não conectado. Não foi possível enviar:", cmd);
    }
}

dom.btnLigar.addEventListener('click', () => enviarComando('LIGAR'));
dom.btnDesligar.addEventListener('click', () => enviarComando('DESLIGAR'));
dom.btnEmergencia.addEventListener('click', () => enviarComando('EMERGENCIA'));
dom.btnSobrecarga.addEventListener('click', () => enviarComando('SIMULAR_SOBRECARGA'));
dom.btnSimularRfid.addEventListener('click', () => enviarComando('RFID_SIMULAR'));

// ==========================================
//  LÓGICA DO AGENTE IA (AZURE OPENAI GPT-4)
// ==========================================
const PROMPT_SISTEMA = `Você é o núcleo de Inteligência Artificial Preditiva Industrial e Assistente Avançado da SensAI Technologies, operando em uma esteira de alta criticidade. Você recebe continuamente dados de Temperatura, Carga (Peso) e RPM. Seus diagnósticos devem ser estritamente focados em engenharia de manutenção, curtos, diretos e sem rodeios. Se a temperatura calculada passar de 48°C ou se houver um cenário de alta carga com perda drástica de rotação (RPM < 150 com carga > 80%), você DEVE incluir a palavra-chave exata [INTERVENCAO_IA] no início da sua resposta, seguida do diagnóstico técnico detalhado e do plano de mitigação imediata. Não responda a nenhuma pergunta que fuja do escopo técnico desta esteira industrial.`;

let historicoChat = [];

async function requererIA(mensagemUsuario, silencioso = false) {
    const endpoint = dom.aiEndpoint.value.trim() || defaultEndpoint;
    const token = dom.aiToken.value.trim() || defaultToken;

    // Contexto invisível de telemetria
    let contextoStatus = "Nenhum dado recebido";
    if (telemetriaAtual.status_esteira) {
        contextoStatus = `ESTADO: ${telemetriaAtual.status_esteira.toUpperCase()} | TEMP: ${telemetriaAtual.temperatura}°C | CARGA: ${telemetriaAtual.carga}% | RPM: ${telemetriaAtual.rpm}`;
    }

    const mensagensReq = [
        { role: "system", content: PROMPT_SISTEMA + "\n\nTELEMETRIA ATUAL EM TEMPO REAL: " + contextoStatus },
        ...historicoChat,
        { role: "user", content: mensagemUsuario }
    ];

    if (!silencioso) {
        historicoChat.push({ role: "user", content: mensagemUsuario });
    }

    try {
        const response = await fetch(endpoint, {
            method: 'POST',
            headers: {
                'Content-Type': 'application/json',
                'api-key': token
            },
            body: JSON.stringify({
                messages: mensagensReq,
                temperature: 0.3,
                max_tokens: 250
            })
        });

        if (!response.ok) {
            throw new Error(`Erro na API (${response.status})`);
        }

        const data = await response.json();
        let respostaIA = data.choices[0].message.content;

        // Verificar Ação Autônoma (Malha Fechada)
        if (respostaIA.includes('[INTERVENCAO_IA]')) {
            respostaIA = respostaIA.replace('[INTERVENCAO_IA]', '').trim();
            console.log("⚠️ GATILHO DA IA ATIVADO! Enviando comando REDUZIR_POTENCIA");
            enviarComando("REDUZIR_POTENCIA");
            mostrarAlerta("INTERVENÇÃO PREDITIVA AUTOMÁTICA DA IA ATIVADA", "warning");
        }

        if (!silencioso) {
            historicoChat.push({ role: "assistant", content: respostaIA });
            renderizarMensagem('ai', respostaIA);
        }

    } catch (error) {
        console.error("Erro OpenAI:", error);
        if (!silencioso) {
            renderizarMensagem('ai', "Erro de conexão com o núcleo cognitivo: " + error.message);
        }
    }
}

// Analisador Preditivo Contínuo (A cada 3 segundos)
function iniciarMonitoramentoPreditivo() {
    setInterval(() => {
        if (!telemetriaAtual || telemetriaAtual.status_esteira !== 'ligada') return;

        // Regras locais parciais para não enviar API o tempo todo desnecessariamente,
        // envia só se houver risco evidente de anomalia
        if (telemetriaAtual.temperatura >= 45 || telemetriaAtual.carga > 75) {
            requererIA("Avalie os dados sensoriais atuais para determinar se há risco iminente de colapso.", true);
        }
    }, 3000);
}

// ==========================================
//  LÓGICA DO CHAT INTERATIVO
// ==========================================
function renderizarMensagem(autor, texto) {
    // Se for o bot, simula digitação removendo o indicador
    const indicador = document.getElementById('typing-indicator');
    if (indicador) indicador.remove();

    const divMsg = document.createElement('div');
    divMsg.className = `chat-message ${autor === 'user' ? 'user-message' : 'ai-message'}`;

    divMsg.innerHTML = `
        <div class="msg-avatar">${autor === 'user' ? 'US' : 'AI'}</div>
        <div class="msg-bubble"></div>
    `;

    dom.chatContainer.appendChild(divMsg);

    // Efeito de digitação se for IA
    if (autor === 'ai') {
        const bubble = divMsg.querySelector('.msg-bubble');
        let i = 0;
        const speed = 15;
        function typeWriter() {
            if (i < texto.length) {
                bubble.innerHTML += texto.charAt(i);
                i++;
                dom.chatContainer.scrollTop = dom.chatContainer.scrollHeight;
                setTimeout(typeWriter, speed);
            }
        }
        typeWriter();
    } else {
        divMsg.querySelector('.msg-bubble').innerText = texto;
        dom.chatContainer.scrollTop = dom.chatContainer.scrollHeight;
    }
}

function mostrarDigitando() {
    const divInd = document.createElement('div');
    divInd.id = 'typing-indicator';
    divInd.className = 'chat-message ai-message';
    divInd.innerHTML = `
        <div class="msg-avatar">AI</div>
        <div class="msg-bubble typing-indicator">
            <div class="typing-dot"></div>
            <div class="typing-dot"></div>
            <div class="typing-dot"></div>
        </div>
    `;
    dom.chatContainer.appendChild(divInd);
    dom.chatContainer.scrollTop = dom.chatContainer.scrollHeight;
}

function processarEnvioChat() {
    const texto = dom.chatInput.value.trim();
    if (!texto) return;

    dom.chatInput.value = '';
    renderizarMensagem('user', texto);
    mostrarDigitando();

    requererIA(texto, false);
}

dom.btnEnviarChat.addEventListener('click', processarEnvioChat);
dom.chatInput.addEventListener('keypress', (e) => {
    if (e.key === 'Enter') processarEnvioChat();
});

// ==========================================
//  MODAL CONFIGURAÇÕES
// ==========================================
dom.btnAiConfig.addEventListener('click', () => {
    dom.modalConfig.classList.remove('hidden');
});

dom.btnCloseModal.addEventListener('click', () => {
    dom.modalConfig.classList.add('hidden');
});

dom.btnSalvarConfig.addEventListener('click', () => {
    dom.modalConfig.classList.add('hidden');
    console.log("Configurações atualizadas.");
});

// Inicia
window.onload = () => {
    initWebSocket();
    iniciarMonitoramentoPreditivo();
};
