// MITM Modbus + MQTT + Autopoll attivo + Override P via multiplier+offset
// ESP8266 Wemos D1 - mantiene la logica esistente, aggiunge override parametrico via MQTT
// ---------------- includes ----------------
#include <Arduino.h>
#include <SoftwareSerial.h>
#include <ESP8266WiFi.h>
#include <PubSubClient.h>
// ---------------- PINOUT ----------------
const uint8_t INV_RX_PIN   = 13; // D5 (riceve dall'inverter)
const uint8_t INV_TX_PIN   = 4;  // D2 (trasmette verso inverter)
const uint8_t METER_RX_PIN = 14; // D7 (riceve dal meter)
const uint8_t METER_TX_PIN = 12; // D6 (trasmette verso meter)
const uint8_t PIN_DE_INV   = 5;  // D1 - DE/RE lato inverter
const uint8_t PIN_DE_METER = 2;  // GPIO2 - DE/RE lato meter (attenzione al boot)



// ---------------- Wi-Fi e MQTT (forniti) ----------------
const char* ssid = "YOUR_NET";
const char* password = "YOUR_PASSWORD";

WiFiClient espClientQAZxsw2;
PubSubClient client(espClientQAZxsw2);
const char* mqtt_server = "broker.emqx.io";

// MQTT topic base e comandi
const char* TOPIC_CMD_OVERRIDE   = "YOUR_NAME/home/solis/command/override";     // "0" o "1"
const char* TOPIC_CMD_MULTIPLIER = "YOUR_NAME/home/solis/command/multiplier";   // float
const char* TOPIC_CMD_OFFSET     = "YOUR_NAME/home/solis/command/offset";       // float
const char* PREFIX_METER         = "YOUR_NAME/home/solis/meter/";
const char* PREFIX_INVERTER      = "YOUR_NAME/home/solis/inverter/";

// ---------------- SoftwareSerial ----------------
SoftwareSerial invSerial(INV_RX_PIN, INV_TX_PIN);       // rx, tx (inverter)
SoftwareSerial meterSerial(METER_RX_PIN, METER_TX_PIN); // rx, tx (meter)

// ---------------- Modbus bookkeeping ----------------
uint8_t lastReqSlave = 0;
uint16_t lastReqStart = 0;
uint16_t lastReqQty = 0;
unsigned long lastReqMillis = 0;

// registri di interesse (indirizzi)
const uint16_t REG_VOLTAGE   = 0x0000;
const uint16_t REG_CURRENT   = 0x0006;
const uint16_t REG_ACTIVE_P  = 0x000C;
const uint16_t REG_APPARENT  = 0x0012;
const uint16_t REG_REACTIVE  = 0x0018;
const uint16_t REG_PF        = 0x001E;
const uint16_t REG_UNKNW     = 0x0034;
const uint16_t REG_FREQUENCY = 0x0046;

// struttura per mantenere gli ultimi valori e quando sono stati aggiornati
struct ValState {
  float val = NAN;
  unsigned long ts = 0;
  bool isFresh() const { return !isnan(val) && (millis() - ts) < 10000; }
} F_hz, V_volt, I_curr, P_active_meter, S_apparent, Q_reactive, PF_factor, Unknw;

// ---------------- Override parameters ----------------
bool overrideEnabled = false;   // switch via MQTT topic override
float multiplier = 1.0f;        // moltiplicatore applicato a P: P_out = P_in * multiplier + offset
float offset = 0.0f;            // offset applicato dopo moltiplicazione

// ---------------- utility modbus/float ----------------
uint16_t modbus_crc16(const uint8_t *buf, size_t len) {
  uint16_t crc = 0xFFFF;
  for (size_t pos = 0; pos < len; pos++) {
    crc ^= (uint16_t)buf[pos];
    for (int i = 8; i != 0; i--) {
      if ((crc & 0x0001) != 0) {
        crc >>= 1;
        crc ^= 0xA001;
      } else crc >>= 1;
    }
  }
  return crc;
}

float regsToFloat(uint16_t high, uint16_t low) {
  uint32_t u = ((uint32_t)high << 16) | (uint32_t)low;
  float f;
  memcpy(&f, &u, sizeof(f));
  return f;
}

void floatToRegs(float f, uint16_t &high, uint16_t &low) {
  uint32_t u;
  memcpy(&u, &f, sizeof(u));
  high = (uint16_t)(u >> 16);
  low  = (uint16_t)(u & 0xFFFF);
}

// ---------------- MQTT helpers ----------------
unsigned long lastMqttPub = 0;
const unsigned long MQTT_PUB_PERIOD = 2000;

void connectWiFi() {
  Serial.printf("Connessione WiFi a %s\n", ssid);
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println();
  Serial.print("WiFi connesso, IP: ");
  Serial.println(WiFi.localIP());
}

// MQTT callback: gestisce i 3 topic di comando
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  String msg;
  for (unsigned int i = 0; i < length; i++) msg += (char)payload[i];
  msg.trim();

  String t = String(topic);
  Serial.printf("[MQTT] Messaggio su '%s' -> '%s'\n", t.c_str(), msg.c_str());

  if (t == String(TOPIC_CMD_OVERRIDE)) {
    if (msg == "1") {
      overrideEnabled = true;
      Serial.println("[MQTT] Override ENABLED");
    } else {
      overrideEnabled = false;
      Serial.println("[MQTT] Override DISABLED");
    }
  } else if (t == String(TOPIC_CMD_MULTIPLIER)) {
    float v = msg.toFloat();
    if (!isnan(v)) {
      multiplier = v;
      Serial.printf("[MQTT] MULTIPLIER impostato a %.6f\n", multiplier);
    } else Serial.println("[MQTT] MULTIPLIER payload non numerico");
  } else if (t == String(TOPIC_CMD_OFFSET)) {
    float v = msg.toFloat();
    if (!isnan(v)) {
      offset = v;
      Serial.printf("[MQTT] OFFSET impostato a %.6f\n", offset);
    } else Serial.println("[MQTT] OFFSET payload non numerico");
  }
}

void mqttReconnect() {
  while (!client.connected()) {
    Serial.print("Connessione MQTT...");
    if (client.connect("esp_solis_mitm")) {
      Serial.println("connesso");
      client.subscribe(TOPIC_CMD_OVERRIDE);
      client.subscribe(TOPIC_CMD_MULTIPLIER);
      client.subscribe(TOPIC_CMD_OFFSET);
      Serial.println("[MQTT] Sottoscritto ai topics di comando");
    } else {
      Serial.print(" fallita, rc=");
      Serial.println(client.state());
      delay(5000);
    }
  }
}

void mqttPubVal(const char* prefix, const char* name, float val) {
  char buf[32];
  if (isnan(val)) strcpy(buf, "nan");
  else dtostrf(val, 0, 3, buf);
  String topic = String(prefix) + String(name);
  if (client.connected()) {
    client.publish(topic.c_str(), buf);
  }
  Serial.printf("MQTT → %s : %s\n", topic.c_str(), buf);
}

// ---------------- parsing/aggiornamento valori dal meter ----------------
void handleMeterResponse(uint8_t *data, size_t len) {
  if (len < 5) return;
  uint8_t slave = data[0];
  uint8_t func  = data[1];
  if (!(func == 0x03 || func == 0x04)) return;
  uint8_t byteCount = data[2];
  if ((size_t)(3 + byteCount + 2) > len) return;
  if (byteCount % 2 != 0) return;
  uint16_t regsReturned = byteCount / 2;
  for (uint16_t i = 0; i + 1 < regsReturned; i += 2) {
    uint16_t regAddr = lastReqStart + i;
    size_t bpos = 3 + i * 2;
    if (bpos + 3 >= len) break;
    uint16_t hi = ((uint16_t)data[bpos] << 8) | data[bpos + 1];
    uint16_t lo = ((uint16_t)data[bpos + 2] << 8) | data[bpos + 3];
    float f = regsToFloat(hi, lo);
    unsigned long tnow = millis();
    if (regAddr == REG_CURRENT) { I_curr.val = f; I_curr.ts = tnow; mqttPubVal(PREFIX_METER, "current", f); }
    else if (regAddr == REG_ACTIVE_P) { P_active_meter.val = f; P_active_meter.ts = tnow; mqttPubVal(PREFIX_METER, "power_active", f); }
    else if (regAddr == REG_APPARENT) { S_apparent.val = f; S_apparent.ts = tnow; mqttPubVal(PREFIX_METER, "power_apparent", f); }
    else if (regAddr == REG_REACTIVE) { Q_reactive.val = f; Q_reactive.ts = tnow; mqttPubVal(PREFIX_METER, "power_reactive", f); }
    else if (regAddr == REG_PF) { PF_factor.val = f; PF_factor.ts = tnow; mqttPubVal(PREFIX_METER, "power_factor", f); }
    else if (regAddr == REG_VOLTAGE) { V_volt.val = f; V_volt.ts = tnow; mqttPubVal(PREFIX_METER, "voltage", f); }
    else if (regAddr == REG_UNKNW) { Unknw.val = f; Unknw.ts = tnow; mqttPubVal(PREFIX_METER, "0x0034", f); }
    else if (regAddr == REG_FREQUENCY) { F_hz.val = f; F_hz.ts = tnow; mqttPubVal(PREFIX_METER, "frequency", f); }
  }

  Serial.println(F("---- Lettura dal METER (risposta) ----"));
  Serial.printf("F (hz): %.3f V (V): %.3f  I (A): %.3f   P_meter (W): %.3f   S (VA): %.3f   Q (VAr): %.3f   PF: %.4f\n",
    F_hz.val, V_volt.val, I_curr.val, P_active_meter.val, S_apparent.val, Q_reactive.val, PF_factor.val);
  Serial.println(F("---------------------------------------"));
}

// ---------------- modifica risposta all'inverter (mantiene logica esistente) ----------------
// Ora applica multiplier/offset quando overrideEnabled==true alla potenza attiva.
// Le altre grandezze vengono ricalcolate coerentemente usando la P modificata.
bool modifyResponseAndRecalc(uint8_t *frame, size_t &frameLen) {
  if (frameLen < 5) return false;
  uint8_t func  = frame[1];//01
  if (!(func == 0x04)) return false;//04
  uint8_t byteCount = frame[2];//0C (=12)
  if (3 + byteCount + 2 != frameLen) return false;
  uint16_t regsReturned = byteCount / 2;//(=12/2)
  bool modified = false;

  for (uint16_t i = 0; i + 1 < regsReturned; i += 2) {
    uint16_t regAddr = lastReqStart + i;
    size_t bpos = 3 + i * 2;
    if (bpos + 3 >= frameLen) break;
    uint16_t hi = ((uint16_t)frame[bpos] << 8) | frame[bpos + 1];
    uint16_t lo = ((uint16_t)frame[bpos + 2] << 8) | frame[bpos + 3];
    float original = regsToFloat(hi, lo);
    float newVal = original;
    bool willReplace = false;

    // apply override transformation only to ACTIVE POWER register
    if (overrideEnabled){
      if (regAddr == REG_ACTIVE_P) {
        if (!isnan(original)) {
          newVal = original * multiplier + offset;
          willReplace = true;
        }
      } else if (regAddr == REG_REACTIVE) {
        // // Q from S and P (use modified P if override enabled)
        // float P = original; // fallback
        // // determine P to use: if we have active power meter var, prefer that (and apply override if enabled)
        // float baseP = !isnan(P_active_meter.val) ? P_active_meter.val : NAN;
        // if (!isnan(baseP)) {
        //   if (overrideEnabled) baseP = baseP * multiplier + offset;
        // }
        // float S = !isnan(S_apparent.val) ? S_apparent.val : (isnan(V_volt.val) || isnan(I_curr.val) ? NAN : V_volt.val * I_curr.val);
        // if (!isnan(baseP) && !isnan(S)) {
        //   float Q = sqrt(max(0.0f, S*S - baseP*baseP));
        //   if (!isnan(Q_reactive.val) && Q_reactive.val < 0) Q = -Q;
        //   newVal = Q; willReplace = true;
        willReplace = false;
        
      } else if (regAddr == REG_APPARENT) {
        float baseP = !isnan(P_active_meter.val) ? P_active_meter.val : NAN;
        if (!isnan(baseP)) baseP = baseP * multiplier + offset;
        float Q = !isnan(Q_reactive.val) ? Q_reactive.val : NAN;
        float S = NAN;
        if (!isnan(baseP) && !isnan(Q)) S = sqrt(baseP*baseP + Q*Q);
        else if (!isnan(V_volt.val) && !isnan(I_curr.val)) S = V_volt.val * (I_curr.val * multiplier + offset/V_volt.val);///non proprio corretto
        if (!isnan(S)) { newVal = S; willReplace = true; }
      } else if (regAddr == REG_CURRENT) {
        // float S = !isnan(S_apparent.val) ? S_apparent.val : (isnan(P_active_meter.val) || isnan(PF_factor.val) ? NAN : fabs(P_active_meter.val / PF_factor.val));
        // // if override enabled, recompute S using overridden P and PF        
        // float pf = !isnan(PF_factor.val) ? PF_factor.val : 1.0f;
        // if (!isnan(pf) && fabs(pf) > 1e-6) {
        //   float baseP = !isnan(P_active_meter.val) ? P_active_meter.val : NAN;
        //   if (!isnan(baseP)) {
        //     float Pover = baseP * multiplier + offset;
        //     S = fabs(Pover / pf);
        //   }
        // }        
        float baseP = !isnan(P_active_meter.val) ? P_active_meter.val : NAN;
        if (!isnan(baseP)) baseP = baseP * multiplier + offset;
        float Q = !isnan(Q_reactive.val) ? Q_reactive.val : NAN;
        float S = NAN;
        if (!isnan(baseP) && !isnan(Q)) S = sqrt(baseP*baseP + Q*Q);

        //if (isnan(S) && !isnan(P_active_meter.val) && !isnan(PF_factor.val)) S = fabs(P_active_meter.val / PF_factor.val);
        if (!isnan(S) && !isnan(V_volt.val) && V_volt.val > 0.0f) {
          newVal = S / V_volt.val;
          willReplace = true;
        }
      } else if (regAddr == REG_PF) {
        float baseP = !isnan(P_active_meter.val) ? P_active_meter.val : NAN;
        if (!isnan(baseP)) baseP = baseP * multiplier + offset;
        float S = !isnan(S_apparent.val) ? S_apparent.val : (isnan(V_volt.val) || isnan(I_curr.val) ? NAN : V_volt.val * I_curr.val);
        if (!isnan(baseP) && !isnan(S) && S != 0.0f) {
          newVal = baseP / S; willReplace = true;
        }
      }
    }
    else willReplace = false;

    if (willReplace) {
      uint16_t nhi, nlo;
      floatToRegs(newVal, nhi, nlo);
      frame[bpos]     = (uint8_t)(nhi >> 8);
      frame[bpos + 1] = (uint8_t)(nhi & 0xFF);
      frame[bpos + 2] = (uint8_t)(nlo >> 8);
      frame[bpos + 3] = (uint8_t)(nlo & 0xFF);
      modified = true;
      Serial.printf("[MODIFY] reg 0x%04X: original=%.4f -> sent=%.4f\n", regAddr, original, newVal);
    } else {
      Serial.printf("[PASS] reg 0x%04X: value=%.4f (forward originale)\n", regAddr, original);
    }
    
    // Pubblica ciò che viene inviato all'inverter (modificato o no)
    float publishedVal = willReplace ? regsToFloat(((uint16_t)frame[bpos] << 8) | frame[bpos+1],
                                                   ((uint16_t)frame[bpos+2] << 8) | frame[bpos+3])
                                     : original;
    if (regAddr == REG_CURRENT) mqttPubVal(PREFIX_INVERTER, "current", publishedVal);
    else if (regAddr == REG_ACTIVE_P) mqttPubVal(PREFIX_INVERTER, "power_active", publishedVal);
    else if (regAddr == REG_APPARENT) mqttPubVal(PREFIX_INVERTER, "power_apparent", publishedVal);
    else if (regAddr == REG_REACTIVE) mqttPubVal(PREFIX_INVERTER, "power_reactive", publishedVal);
    else if (regAddr == REG_PF) mqttPubVal(PREFIX_INVERTER, "power_factor", publishedVal);
    else if (regAddr == REG_VOLTAGE) mqttPubVal(PREFIX_INVERTER, "voltage", publishedVal);
    else if (regAddr == REG_FREQUENCY) mqttPubVal(PREFIX_INVERTER, "frequency", publishedVal);
  }

  if (modified) {
    uint16_t crc = modbus_crc16(frame, frameLen - 2);
    frame[frameLen - 2] = crc & 0xFF;
    frame[frameLen - 1] = (crc >> 8) & 0xFF;
  }
  return modified;
}

// ---------------- DE + forwarding helper ----------------
void writeWithDE(SoftwareSerial &sw, uint8_t dePin, const uint8_t *buf, size_t len) {
  if (len == 0) return;
  digitalWrite(dePin, HIGH);
  delayMicroseconds(100);
  for (size_t i = 0; i < len; ++i) sw.write(buf[i]);
  sw.flush();
  delayMicroseconds(100);
  digitalWrite(dePin, LOW);
}

// ---------------- read raw registers from meter (active request) ----------------
bool readMeterRegs(uint8_t slave, uint16_t startReg, uint16_t qty, uint8_t *resp, size_t &respLen) {
  uint8_t req[8];
  req[0] = slave;
  req[1] = 0x04; // Read Input Registers
  req[2] = (uint8_t)(startReg >> 8);
  req[3] = (uint8_t)(startReg & 0xFF);
  req[4] = (uint8_t)(qty >> 8);
  req[5] = (uint8_t)(qty & 0xFF);
  uint16_t crc = modbus_crc16(req, 6);
  req[6] = crc & 0xFF;
  req[7] = (crc >> 8) & 0xFF;

  writeWithDE(meterSerial, PIN_DE_METER, req, 8);
  Serial.printf("[AUTOPOLL] Request -> slave=0x%02X start=0x%04X qty=%u\n", slave, startReg, qty);

  unsigned long start = millis();
  respLen = 0;
  const unsigned long RESP_TIMEOUT = 400;
  while (millis() - start < RESP_TIMEOUT) {
    while (meterSerial.available() && respLen < 256) {
      resp[respLen++] = (uint8_t)meterSerial.read();
    }
    if (respLen >= 5) {
      uint8_t bc = resp[2];
      size_t expected = 3 + (size_t)bc + 2;
      if (respLen >= expected) break;
    }
  }

  if (respLen < 5) {
    Serial.println("[AUTOPOLL] No response or too short from meter.");
    return false;
  }
  Serial.printf("[AUTOPOLL] Response ricevuto, len=%u\n", (unsigned)respLen);
  return true;
}

// ---------------- costruisci e invia risposta Modbus simulata al inverter ----------------
void sendSimulatedResponseToInverter(uint8_t slave, uint16_t regAddr, float value) {
  // costruisce una response function 0x04 con 4 byte di dati (float32 BE words)
  uint8_t frame[3 + 4 + 2]; // addr,func,bytecount + 4 data + 2 crc
  frame[0] = slave;
  frame[1] = 0x04;
  frame[2] = 4; // byte count
  uint16_t hi, lo;
  floatToRegs(value, hi, lo);
  frame[3] = (uint8_t)(hi >> 8);
  frame[4] = (uint8_t)(hi & 0xFF);
  frame[5] = (uint8_t)(lo >> 8);
  frame[6] = (uint8_t)(lo & 0xFF);
  uint16_t crc = modbus_crc16(frame, 7);
  frame[7] = crc & 0xFF;
  frame[8] = (crc >> 8) & 0xFF;

  // invio al lato inverter
  writeWithDE(invSerial, PIN_DE_INV, frame, sizeof(frame));
  Serial.printf("[AUTOPOLL] Inviata risposta simulata a inverter: reg 0x%04X val=%.3f\n", regAddr, value);
  // pubblica su MQTT (inverter prefix)
  // scegli nome topic in base a regAddr
  if (regAddr == REG_CURRENT) mqttPubVal(PREFIX_INVERTER, "current", value);
  else if (regAddr == REG_ACTIVE_P) mqttPubVal(PREFIX_INVERTER, "power_active", value);
  else if (regAddr == REG_APPARENT) mqttPubVal(PREFIX_INVERTER, "power_apparent", value);
  else if (regAddr == REG_REACTIVE) mqttPubVal(PREFIX_INVERTER, "power_reactive", value);
  else if (regAddr == REG_PF) mqttPubVal(PREFIX_INVERTER, "power_factor", value);
  else if (regAddr == REG_VOLTAGE) mqttPubVal(PREFIX_INVERTER, "voltage", value);
  else if (regAddr == REG_FREQUENCY) mqttPubVal(PREFIX_INVERTER, "frequency", value);
}

// ---------------- Auto Polling Meter logic ----------------
unsigned long lastInvActivity = 0;
const unsigned long INV_TIMEOUT = 5000; // 5 s
unsigned long lastAutoPoll = 0;
const unsigned long POLL_INTERVAL = 2000; // ms

void autoPollMeterIfNeeded() {
  if (millis() - lastAutoPoll < POLL_INTERVAL) return;
  lastAutoPoll = millis();

  Serial.println("[AUTOPOLL] Inverter inattivo: avvio polling attivo del meter...");

  uint8_t resp[256];
  size_t respLen;

  // Current
  if (readMeterRegs(1, REG_CURRENT, 2, resp, respLen)) {
    lastReqSlave = 1; lastReqStart = REG_CURRENT;
    handleMeterResponse(resp, respLen);
    // send to inverter the current (no modification in current formula except recompute if override affects I)
    float valToSend = I_curr.val;
    // if override enabled, recompute I from new P if possible
    if (overrideEnabled && !isnan(P_active_meter.val) && !isnan(PF_factor.val) && fabs(PF_factor.val) > 1e-6 && !isnan(V_volt.val)) {
      float Pover = P_active_meter.val * multiplier + offset;
      float Sover = fabs(Pover / PF_factor.val);
      if (!isnan(Sover) && V_volt.val > 0.0f) valToSend = Sover / V_volt.val;
    }
    sendSimulatedResponseToInverter(1, REG_CURRENT, valToSend);
  }

  // Active Power
  if (readMeterRegs(1, REG_ACTIVE_P, 2, resp, respLen)) {
    lastReqSlave = 1; lastReqStart = REG_ACTIVE_P;
    handleMeterResponse(resp, respLen);
    float pout = P_active_meter.val;
    if (overrideEnabled && !isnan(pout)) pout = pout * multiplier + offset;
    sendSimulatedResponseToInverter(1, REG_ACTIVE_P, pout);
  }

  // Apparent
  if (readMeterRegs(1, REG_APPARENT, 2, resp, respLen)) {
    lastReqSlave = 1; lastReqStart = REG_APPARENT;
    handleMeterResponse(resp, respLen);
    float Sout = S_apparent.val;
    // if we can recalc S from modified P and Q, do it
    if (overrideEnabled && !isnan(P_active_meter.val) && !isnan(Q_reactive.val)) {
      float Pover = P_active_meter.val * multiplier + offset;
      Sout = sqrt(Pover*Pover + Q_reactive.val*Q_reactive.val);
    }
    sendSimulatedResponseToInverter(1, REG_APPARENT, Sout);
  }

  // Reactive
  if (readMeterRegs(1, REG_REACTIVE, 2, resp, respLen)) {
    lastReqSlave = 1; lastReqStart = REG_REACTIVE;
    handleMeterResponse(resp, respLen);
    float Qout = Q_reactive.val;
    if (overrideEnabled && !isnan(P_active_meter.val) && !isnan(S_apparent.val)) {
      float Pover = P_active_meter.val * multiplier + offset;
      float Qcalc = sqrt(max(0.0f, S_apparent.val*S_apparent.val - Pover*Pover));
      if (!isnan(Q_reactive.val) && Q_reactive.val < 0) Qcalc = -Qcalc;
      Qout = Qcalc;
    }
    sendSimulatedResponseToInverter(1, REG_REACTIVE, Qout);
  }

  // PF
  if (readMeterRegs(1, REG_PF, 2, resp, respLen)) {
    lastReqSlave = 1; lastReqStart = REG_PF;
    handleMeterResponse(resp, respLen);
    float PFout = PF_factor.val;
    if (overrideEnabled && !isnan(P_active_meter.val) && !isnan(S_apparent.val)) {
      float Pover = P_active_meter.val * multiplier + offset;
      if (!isnan(S_apparent.val) && S_apparent.val != 0.0f) PFout = Pover / S_apparent.val;
    }
    sendSimulatedResponseToInverter(1, REG_PF, PFout);
  }

  Serial.println("[AUTOPOLL] Ciclo autopoll completato.");
}

// ---------------- buffer / frammentazione ----------------
const size_t BUF_SZ = 512;
uint8_t bufFromInv[BUF_SZ]; size_t bufFromInvLen = 0;
uint8_t bufFromMeter[BUF_SZ]; size_t bufFromMeterLen = 0;
unsigned long lastInvByteMillis = 0;
unsigned long lastMeterByteMillis = 0;
const unsigned long FRAME_TIMEOUT = 5; // ms

void flushInvBufferIfStale() {
  if (bufFromInvLen == 0) return;
  if (millis() - lastInvByteMillis < FRAME_TIMEOUT) return;
  if (bufFromInvLen = 8) {
    uint8_t slave = bufFromInv[0];
    uint8_t func  = bufFromInv[1];
    if (func == 0x03 || func == 0x04) {
      if (bufFromInvLen >= 8) {
        uint16_t start = ((uint16_t)bufFromInv[2] << 8) | bufFromInv[3];
        uint16_t qty   = ((uint16_t)bufFromInv[4] << 8) | bufFromInv[5];
        lastReqSlave = slave; lastReqStart = start; lastReqQty = qty;
        lastReqMillis = millis();
        Serial.printf("[REQ] saved: slave=0x%02X start=0x%04X qty=%u\n", slave, start, qty);
        
      }
    }
    // forward request to meter
    writeWithDE(meterSerial, PIN_DE_METER, bufFromInv, bufFromInvLen);
  }
  bufFromInvLen = 0;
}

void flushMeterBufferIfStale() {
  if (bufFromMeterLen == 0) return;
  if (millis() - lastMeterByteMillis < FRAME_TIMEOUT) return;
  if (bufFromMeterLen > 5) {
    // handle and then forward (possibly modified)
    handleMeterResponse(bufFromMeter, bufFromMeterLen);
    bool mod = modifyResponseAndRecalc(bufFromMeter, bufFromMeterLen);
    writeWithDE(invSerial, PIN_DE_INV, bufFromMeter, bufFromMeterLen);
    Serial.println(mod ? F("[INFO] Frame modificato e inviato all'inverter.") : F("[INFO] Frame inoltrato inalterato all'inverter."));
  } else {
    // forward anyway
    //writeWithDE(invSerial, PIN_DE_INV, bufFromMeter, bufFromMeterLen);
  }
  bufFromMeterLen = 0;
}

// ---------------- setup / loop ----------------
void setup() {
  Serial.begin(115200);
  delay(100);
  Serial.println(F("Avvio MITM Modbus + MQTT + Autopoll + Override (mult* + offset)"));

  // boot-safe: PIN_DE_METER (GPIO2) spesso deve rimanere HIGH at boot - inizializzo come INPUT_PULLUP brevemente
  pinMode(PIN_DE_METER, INPUT_PULLUP);
  delay(5);

  pinMode(PIN_DE_INV, OUTPUT);
  pinMode(PIN_DE_METER, OUTPUT);
  digitalWrite(PIN_DE_INV, LOW);
  digitalWrite(PIN_DE_METER, LOW);

  invSerial.begin(9600);
  meterSerial.begin(9600);

  connectWiFi();
  client.setServer(mqtt_server, 1883);
  client.setCallback(mqttCallback);

  lastInvActivity = millis();
  Serial.println(F("Pronto."));
}

void loop() {
  // MQTT housekeeping
  if (!client.connected()) mqttReconnect();
  client.loop();

  bool invSeenThisLoop = false;

  // READ: inverter -> buffer
  while (invSerial.available()) {
    if (bufFromInvLen < BUF_SZ) bufFromInv[bufFromInvLen++] = (uint8_t)invSerial.read();
    else invSerial.read();
    lastInvByteMillis = millis();
    invSeenThisLoop = true;
  }

  // READ: meter -> buffer
  while (meterSerial.available()) {
    if (bufFromMeterLen < BUF_SZ) bufFromMeter[bufFromMeterLen++] = (uint8_t)meterSerial.read();
    else meterSerial.read();
    lastMeterByteMillis = millis();
  }

  // process stale buffers (frame finished)
  flushInvBufferIfStale();
  flushMeterBufferIfStale();

  // track inverter activity
  if (invSeenThisLoop) {
    lastInvActivity = millis();
  } else {
    // if inverter silent for more than threshold -> active poll the meter
    if (millis() - lastInvActivity > INV_TIMEOUT) {
      //autoPollMeterIfNeeded();
      // do not update lastInvActivity here - keep autopolling until inverter speaks again
    }
  }

  delay(1);
}
