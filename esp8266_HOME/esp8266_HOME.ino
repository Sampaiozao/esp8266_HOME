#include <ESP8266WiFi.h>
#include <ESP8266WiFiMulti.h>
#include <time.h>
#include <RCSwitch.h>
#include <DHT.h>

// ======================== OTIMIZAÇÕES DE HEAP ========================
#define SINRICPRO_NOSSL
#define WEBSOCKETS_SAVE_RAM

// ======================== DEBUG ========================
// Ativa logs detalhados do SinricPro e WebSocket no Serial Monitor.
#define ENABLE_DEBUG

#include <SinricPro.h>
#include <SinricProSwitch.h>
#include <SinricProTemperaturesensor.h>

// Credenciais Wi-Fi, chaves SinricPro e parâmetros RF (ver secrets.example.h)
#include "secrets.h"

// ======================== PINAGEM HARDWARE ========================
#define RF_PIN         4       // D2 = GPIO4
#define DHT_PIN        14      // D5 = GPIO14
#define DHT_TIPO       DHT22

// ======================== TIMEOUTS E INTERVALOS ========================
#define WIFI_TIMEOUT         120000    // 2 min sem Wi-Fi -> reinicia
#define LED_DURACAO          500
#define AUTOOFF_DELAY        1000      // 1s: backup (state=false no callback é o fix principal)
#define SENSOR_INTERVALO     60000     // Lê sensor a cada 1 minuto
#define KEEPALIVE_INTERVALO  300000    // Envio forçado de temp a cada 5 minutos
#define TEMP_LIMIAR          0.3
#define HUM_LIMIAR           0.7

#define HEAP_CHECK_INTERVALO 30000
#define HEAP_MINIMO          6144
#define BLOCO_MINIMO         4096

#define WIFI_CHECK_INTERVALO   5000    // Verifica WiFi.status() a cada 5s
#define WIFI_RECONN_INTERVALO  30000   // wifiMulti.run() a cada 30s (só se desligado)

// Sync periódico do estado do switch para manter o dispositivo "online"
// no Google Home. O backend do SinricPro precisa de atividade per-device;
// sem isto, o sensor de temperatura fica online mas o switch fica offline.
// Confirmado pelo diagnóstico: Cenário B (WebSocket vivo, zero desconexões,
// todos os sendTemperatureEvent OK, mas switch offline no Google Home).
#define SWITCH_SYNC_INTERVALO  900000  // 15 minutos

// ======================== WATCHDOG DE DOIS NÍVEIS ========================
//
// Tier 1 — Desconexão confirmada:
//   Se isConnected() fica FALSE por mais de RECONN_TIMEOUT, o auto-reconnect
//   do SDK falhou. Reiniciar.
//
// Tier 2 — Possível zombie:
//   tempoUltimaCloudOK é atualizado APENAS quando há comunicação real
//   (onConnected, onPowerState, ou send*Event retorna true).
//   Se não é atualizado durante CLOUD_TIMEOUT, algo está mal:
//   - Conexão zombie (sends falham porque TCP buffer encheu/socket morreu)
//   - DHT avariado E portão não usado (restart aceitável neste caso)
//
#define RECONN_TIMEOUT  120000   // 2 min: auto-reconnect do SDK falhou
#define CLOUD_TIMEOUT   600000   // 10 min: sem atividade real confirmada

// ======================== OBJECTOS GLOBAIS ========================
ESP8266WiFiMulti wifiMulti;
RCSwitch mySwitch = RCSwitch();
DHT dht(DHT_PIN, DHT_TIPO);
SinricProSwitch& myGate = SinricPro[SWITCH_ID];
SinricProTemperaturesensor& mySensor = SinricPro[TEMP_SENSOR_ID];

// ======================== VARIAVEIS DE ESTADO ========================

// --- Watchdog Cloud (Tier 2) ---
// Atualizado APENAS em: onConnected, onPowerState, send*Event com retorno true.
// NÃO é atualizado por isConnected() no loop (isso era o bug original).
unsigned long tempoUltimaCloudOK = 0;

// --- Watchdog Cloud (Tier 1) ---
unsigned long tempoDesdeDesconexao = 0;
bool conectadoAnterior = false;
bool sinricJaConectouUmaVez = false;

// --- Wi-Fi ---
unsigned long tempoUltimoWifiOK = 0;
unsigned long ultimoCheckWifi = 0;
unsigned long ultimoReconnWifi = 0;

// --- LED ---
bool ledAtivo = false;
unsigned long tempoInicioLed = 0;

// --- Auto-off ---
bool sinricAutoOffPendente = false;
unsigned long tempoInicioAutoOff = 0;

// --- Sensor ---
unsigned long ultimoSensorEnvio = 0;
unsigned long ultimoEnvioForcado = 0;
float ultimaTemp = NAN;
float ultimaHum = NAN;

// --- Switch sync ---
unsigned long ultimoSwitchSync = 0;

// --- Outros ---
unsigned long ultimoCheckRelogio = 0;
unsigned long ultimoCheckHeap = 0;
bool reinicioDiarioFeito = false;

// ======================== FUNÇÕES ========================
void reiniciarSeguro() {
  Serial.println(F("A reiniciar o ESP de forma segura..."));
  WiFi.disconnect(true);
  delay(500);
  ESP.restart();
}

void dispararComandoRF() {
  Serial.println(F("-> A enviar sinal RF do comando..."));
  digitalWrite(LED_BUILTIN, LOW);

  mySwitch.send(RF_CODIGO, RF_BITLENGTH);

  unsigned long agora = millis();
  tempoInicioLed = agora;
  ledAtivo = true;
  tempoInicioAutoOff = agora;
  sinricAutoOffPendente = true;
  ultimoSwitchSync = agora; // Acabámos de gerar atividade no switch

  Serial.println(F("-> Sinal enviado!"));
}

bool onPowerStatePortao(const String &deviceId, bool &state) {
  // PROVA DE COMUNICAÇÃO: recebemos um comando DO servidor.
  tempoUltimaCloudOK = millis();
  ultimoSwitchSync = millis(); // Atividade no switch, reset do sync timer
  Serial.printf_P(PSTR("-> onPowerState: %s (cloudOK atualizado)\n"), state ? "ON" : "OFF");

  if (state) {
    Serial.println(F("-> Google Home: A abrir portao..."));
    dispararComandoRF();

    // FIX CRÍTICO: Modificar 'state' por referência ANTES de retornar.
    // A biblioteca SinricPro lê este valor DEPOIS do callback e envia-o
    // na resposta ao servidor. Ao pôr state=false aqui, a resposta diz:
    //   "comando aceite, estado = OFF"
    // Isto é ATÓMICO — uma única resposta, sem race condition.
    //
    // ANTES (partido):
    //   1. Callback retorna true com state=ON -> servidor grava ON
    //   2. Auto-off envia OFF 1-2.5s depois -> pode chegar no mesmo segundo
    //   3. Servidor recebe ON e OFF no mesmo segundo -> ordem indefinida
    //
    // AGORA (corrigido):
    //   1. Callback retorna true com state=OFF -> servidor grava OFF
    //   2. Auto-off reforça OFF depois (redundante mas inofensivo)
    //   3. Nunca há conflito de timing
    state = false;
  } else {
    if (sinricAutoOffPendente) {
      sinricAutoOffPendente = false;
      Serial.println(F("-> Auto-OFF cancelado (OFF manual recebido)"));
    }
  }
  return true;
}

// ======================== SETUP ========================
void setup() {
  Serial.begin(115200);
  Serial.println(F("\n\n=== BOOT ==="));

  pinMode(LED_BUILTIN, OUTPUT);
  digitalWrite(LED_BUILTIN, HIGH);

  mySwitch.enableTransmit(RF_PIN);
  mySwitch.setProtocol(RF_PROTOCOLO);
  mySwitch.setPulseLength(RF_PULSO);

  dht.begin();

  WiFi.mode(WIFI_STA);
  WiFi.persistent(false);
  WiFi.setAutoReconnect(true);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);

  wifiMulti.addAP(WIFI1_SSID, WIFI1_PASS);
  wifiMulti.addAP(WIFI2_SSID, WIFI2_PASS);

  Serial.println(F("A iniciar ligacao Wi-Fi..."));

  int tentativas = 0;
  while (wifiMulti.run() != WL_CONNECTED && tentativas < 20) {
    delay(500);
    Serial.print(".");
    tentativas++;
  }

  unsigned long agora = millis();
  tempoUltimoWifiOK = agora;
  tempoUltimaCloudOK = agora; // Grace period para primeira conexão SinricPro

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println(F("\nWi-Fi Ligado com sucesso!"));
    Serial.print(F("IP: ")); Serial.println(WiFi.localIP());
    Serial.print(F("RSSI: ")); Serial.print(WiFi.RSSI()); Serial.println(F(" dBm"));
  } else {
    Serial.println(F("\nWi-Fi nao ligado no arranque."));
  }

  configTime("WET0WEST,M3.5.0/1,M10.5.0/2", "pool.ntp.org", "time.google.com");

  SinricPro.onConnected([]() {
    sinricJaConectouUmaVez = true;
    unsigned long agora = millis();

    // PROVA DE COMUNICAÇÃO: handshake WebSocket completado com sucesso.
    tempoUltimaCloudOK = agora;

    ultimoSensorEnvio = agora;
    ultimoEnvioForcado = agora;
    ultimoSwitchSync = agora;
    ultimaTemp = NAN;
    ultimaHum = NAN;

    Serial.println(F("SinricPro Online! (cloudOK atualizado)"));
    Serial.print(F("Heap: ")); Serial.println(ESP.getFreeHeap());

    // Sincronizar estado do switch ao reconectar
    myGate.sendPowerStateEvent(false);
  });

  SinricPro.onDisconnected([]() {
    Serial.println(F("SinricPro Offline! (SDK vai tentar auto-reconnect)"));
  });

  myGate.onPowerState(onPowerStatePortao);
  SinricPro.begin(APP_KEY, APP_SECRET);

  Serial.println(F("=== SETUP COMPLETO ===\n"));
}

// ======================== LOOP ========================
void loop() {
  unsigned long agora = millis();

  // ---------------------------------------------------------------
  // 1. Wi-Fi — verificação com rate limiting
  // ---------------------------------------------------------------
  if (agora - ultimoCheckWifi >= WIFI_CHECK_INTERVALO) {
    ultimoCheckWifi = agora;

    if (WiFi.status() == WL_CONNECTED) {
      tempoUltimoWifiOK = agora;
    } else {
      if (agora - ultimoReconnWifi >= WIFI_RECONN_INTERVALO) {
        ultimoReconnWifi = agora;
        Serial.print(F("Wi-Fi desligado. A tentar reconectar... "));
        if (wifiMulti.run() == WL_CONNECTED) {
          tempoUltimoWifiOK = agora;
          Serial.println(F("OK!"));
          Serial.print(F("IP: ")); Serial.println(WiFi.localIP());
        } else {
          Serial.println(F("falhou."));
        }
      }
    }
  }

  // ---------------------------------------------------------------
  // 2. SinricPro — processar WebSocket (ping/pong, comandos, etc.)
  // ---------------------------------------------------------------
  SinricPro.handle();

  // ---------------------------------------------------------------
  // 3. Deteção de transições de estado da conexão
  //    NÃO atualizamos tempoUltimaCloudOK aqui. Isso é o que estava
  //    partido. A única coisa que fazemos é monitorar transições para
  //    o Tier 1 do watchdog e para diagnóstico.
  // ---------------------------------------------------------------
  bool conectadoAgora = SinricPro.isConnected();

  if (!conectadoAgora && conectadoAnterior) {
    // Transição ON -> OFF: acabámos de perder a conexão
    tempoDesdeDesconexao = agora;
    Serial.printf_P(PSTR("WebSocket: ON -> OFF (heap=%u)\n"), ESP.getFreeHeap());
  }

  if (conectadoAgora && !conectadoAnterior && sinricJaConectouUmaVez) {
    // Transição OFF -> ON: acabámos de reconectar
    // (onConnected já atualiza tempoUltimaCloudOK, isto é só log)
    Serial.println(F("WebSocket: OFF -> ON (reconectado)"));
  }

  conectadoAnterior = conectadoAgora;

  // --- LED ---
  if (ledAtivo && (agora - tempoInicioLed >= LED_DURACAO)) {
    digitalWrite(LED_BUILTIN, HIGH);
    ledAtivo = false;
  }

  // --- AUTO-OFF (com retry) ---
  // Se sendPowerStateEvent falhar (rate limit da biblioteca), tenta novamente
  // a cada 3 segundos. Desiste após 30 segundos (switch sync apanha depois).
  if (sinricAutoOffPendente && (agora - tempoInicioAutoOff >= AUTOOFF_DELAY)) {
    if (conectadoAgora) {
      bool ok = myGate.sendPowerStateEvent(false);
      if (ok) {
        tempoUltimaCloudOK = agora;
        ultimoSwitchSync = agora; // Evitar switch sync logo a seguir
        sinricAutoOffPendente = false;
        Serial.println(F("-> Auto-OFF: enviado OK"));
      } else {
        // Falhou (provavelmente throttled). Agendar retry em 3 segundos.
        tempoInicioAutoOff = agora - AUTOOFF_DELAY + 3000;
        Serial.println(F("-> Auto-OFF: FALHOU (throttled?), retry em 3s..."));
      }
    }
    // Desistir após 30 segundos de tentativas (switch sync trata depois)
    if (sinricAutoOffPendente && (agora - tempoInicioAutoOff >= 30000)) {
      sinricAutoOffPendente = false;
      Serial.println(F("-> Auto-OFF: desistiu apos 30s"));
    }
  }

  // ---------------------------------------------------------------
  // SWITCH SYNC — manter o switch "online" no Google Home
  //
  // O backend do SinricPro/Google Home precisa de atividade per-device.
  // O sensor de temperatura envia dados a cada 5 min (fica online),
  // mas o switch nunca envia nada proativamente -> fica offline.
  //
  // NÃO envia se auto-off estiver pendente (evita roubar o rate limit).
  // ---------------------------------------------------------------
  if (conectadoAgora && !sinricAutoOffPendente && (agora - ultimoSwitchSync >= SWITCH_SYNC_INTERVALO)) {
    ultimoSwitchSync = agora;
    bool ok = myGate.sendPowerStateEvent(false);
    if (ok) {
      tempoUltimaCloudOK = agora;
    }
    Serial.printf_P(PSTR("-> Switch sync: %s\n"), ok ? "OFF enviado" : "FALHOU");
  }

  // ---------------------------------------------------------------
  // SENSOR + KEEPALIVE
  // Cada envio bem-sucedido atualiza tempoUltimaCloudOK.
  // Para uma conexão zombie, os primeiros envios "sucedem" localmente
  // (TCP buffer), mas eventualmente o TCP falha e sendTemperatureEvent
  // retorna false. A partir daí, tempoUltimaCloudOK para de ser
  // atualizado e o Tier 2 do watchdog dispara.
  // ---------------------------------------------------------------
  if (agora - ultimoSensorEnvio >= SENSOR_INTERVALO) {
    ultimoSensorEnvio = agora;

    float temp = dht.readTemperature();
    float hum = dht.readHumidity();

    if (!isnan(temp) && !isnan(hum)) {
      bool mudou = isnan(ultimaTemp) ||
                   fabs(temp - ultimaTemp) >= TEMP_LIMIAR ||
                   fabs(hum - ultimaHum) >= HUM_LIMIAR;
      bool forcar = (agora - ultimoEnvioForcado >= KEEPALIVE_INTERVALO);

      if (conectadoAgora && (mudou || forcar)) {
        bool ok = mySensor.sendTemperatureEvent(temp, hum);
        if (ok) {
          ultimaTemp = temp;
          ultimaHum = hum;
          ultimoEnvioForcado = agora;
          tempoUltimaCloudOK = agora; // Send aceite (pelo menos a nível local)
          Serial.printf_P(PSTR("DHT22: T=%.1fC H=%.0f%% enviado (cloudOK atualizado)\n"), temp, hum);
        } else {
          // Send falhou! Possível conexão morta.
          // NÃO atualizamos tempoUltimaCloudOK -> watchdog Tier 2 vai disparar.
          Serial.println(F("DHT22: FALHA ao enviar! Conexao possivelmente morta."));
        }
      } else {
        // Leitura OK mas sem envio (sem mudança significativa e keepalive ainda não expirou)
        Serial.printf_P(PSTR("DHT22: T=%.1fC H=%.0f%% (sem alteracao, nao enviado)\n"), temp, hum);
      }
    } else {
      Serial.println(F("DHT22: Erro na leitura do sensor!"));
    }
  }

  // ---------------------------------------------------------------
  // WATCHDOG HEAP
  // ---------------------------------------------------------------
  if (agora - ultimoCheckHeap >= HEAP_CHECK_INTERVALO) {
    ultimoCheckHeap = agora;
    uint32_t freeHeap = ESP.getFreeHeap();
    uint32_t maxBlock = ESP.getMaxFreeBlockSize();
    if (freeHeap < HEAP_MINIMO || maxBlock < BLOCO_MINIMO) {
      Serial.printf_P(PSTR("HEAP CRITICA! free=%u block=%u. A reiniciar...\n"), freeHeap, maxBlock);
      reiniciarSeguro();
    }
    // Status periódico (a cada 30s) para visibilidade total
    Serial.printf_P(PSTR("[STATUS] uptime=%lus heap=%u bloco=%u wifi=%ddBm cloud=%s\n"),
                    agora / 1000, freeHeap, maxBlock,
                    WiFi.RSSI(),
                    conectadoAgora ? "ON" : "OFF");
  }

  // ---------------------------------------------------------------
  // WATCHDOG WI-FI
  // ---------------------------------------------------------------
  if (agora - tempoUltimoWifiOK >= WIFI_TIMEOUT) {
    Serial.println(F("Sem Wi-Fi ha muito tempo! A reiniciar..."));
    reiniciarSeguro();
  }

  // ---------------------------------------------------------------
  // WATCHDOG CLOUD — TIER 1: Desconexão confirmada
  //
  // isConnected() está FALSE há mais de RECONN_TIMEOUT.
  // O SDK tentou auto-reconnect e falhou. Reiniciar.
  // ---------------------------------------------------------------
  if (!conectadoAgora && sinricJaConectouUmaVez &&
      (agora - tempoDesdeDesconexao >= RECONN_TIMEOUT)) {
    Serial.printf_P(PSTR("Cloud Tier1: Desconectado ha %lus, auto-reconnect falhou! A reiniciar...\n"),
                    (agora - tempoDesdeDesconexao) / 1000);
    reiniciarSeguro();
  }

  // ---------------------------------------------------------------
  // WATCHDOG CLOUD — TIER 2: Sem atividade confirmada
  //
  // tempoUltimaCloudOK não é atualizado há CLOUD_TIMEOUT.
  // Isto acontece quando:
  // - sendTemperatureEvent() retorna false (TCP morto -> conexão zombie)
  // - DHT avariado + portão não usado (restart aceitável)
  //
  // Se a conexão estivesse realmente viva:
  // - Envios de temp a cada 1-5 min atualizariam tempoUltimaCloudOK
  // - Comandos onPowerState atualizariam tempoUltimaCloudOK
  //
  // NOTA: Para uma conexão zombie "fresca", os envios podem
  // "suceder" localmente durante alguns minutos (TCP buffer).
  // Mas eventualmente o TCP falha e os envios começam a retornar
  // false. O Tier 2 dispara CLOUD_TIMEOUT depois disso.
  // ---------------------------------------------------------------
  if (sinricJaConectouUmaVez && (agora - tempoUltimaCloudOK >= CLOUD_TIMEOUT)) {
    Serial.printf_P(PSTR("Cloud Tier2: Sem atividade real ha %lus! A reiniciar...\n"),
                    (agora - tempoUltimaCloudOK) / 1000);
    reiniciarSeguro();
  }

  // ---------------------------------------------------------------
  // REINÍCIO DIÁRIO DE MANUTENÇÃO (4:00 AM)
  // ---------------------------------------------------------------
  if (agora - ultimoCheckRelogio >= 10000) {
    ultimoCheckRelogio = agora;

    time_t tempoAtual = time(nullptr);
    struct tm* horaLocal = localtime(&tempoAtual);

    if (horaLocal->tm_year > (2020 - 1900)) {
      if (horaLocal->tm_hour == 4 && horaLocal->tm_min == 0 && !reinicioDiarioFeito && !ledAtivo) {
        reinicioDiarioFeito = true;
        Serial.println(F("Manutencao diaria (04:00): A reiniciar..."));
        reiniciarSeguro();
      }
      if (horaLocal->tm_hour != 4) {
        reinicioDiarioFeito = false;
      }
    }
  }

  yield();
}
