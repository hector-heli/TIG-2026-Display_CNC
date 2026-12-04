#include <SPIFFS.h>
#include <WiFi.h>

enum UploadState : uint8_t {
  UPLOAD_IDLE = 0,
  UPLOAD_SENDING,
  UPLOAD_RESPONSE
};

static UploadState uploadState = UPLOAD_IDLE;
static WiFiClient uploadClient;
static File uploadFile;
static uint32_t uploadFileSize = 0;
static uint32_t uploadSent = 0;
static unsigned long uploadRespStartMs = 0;
static unsigned long lastUploadUiMs = 0;
static char uploadBoundary[40];
static char uploadHead[256];
static char uploadTail[64];
static char uploadResp[512];
static uint16_t uploadRespLen = 0;

bool uploadBusy() {
  return uploadState == UPLOAD_SENDING || uploadState == UPLOAD_RESPONSE;
}

static void uploadReadResponse() {
  while (uploadClient.available()) {
    int c = uploadClient.read();
    if (c < 0) break;
    if (uploadRespLen < sizeof(uploadResp) - 1) {
      uploadResp[uploadRespLen++] = (char)c;
      uploadResp[uploadRespLen] = 0;
    }
  }
}

static void uploadFinish(bool ok) {
  if (uploadFile) uploadFile.close();
  uploadClient.stop();
  uploadState = UPLOAD_IDLE;
  state.jobDirty = true;
  state.pageDirty = true;

  if (ok) {
    state.sdFileReady = true;
    grblSetMessage("G-code guardado en SD");
    Serial.printf("SD upload OK: %s (%lu bytes)\n",
                  BOX_FILE_PATH, (unsigned long)uploadFileSize);
    return;
  }

  state.sdFileReady = false;
  const char *msg = "Subida SD fallo";
  if (strstr(uploadResp, "No SD Card")) {
    msg = "SD no presente";
  } else if (strstr(uploadResp, "Authentication")) {
    msg = "SD requiere login";
  } else if (strstr(uploadResp, "not enough space")) {
    msg = "SD sin espacio";
  }
  grblSetError(msg);
  Serial.printf("SD upload FAIL: %s\n", uploadResp);
}

bool boxUploadToSd() {
  if (uploadBusy()) {
    grblSetMessage("Subida en curso");
    return false;
  }
  if (state.jobState == JOB_RUNNING || state.jobState == JOB_PAUSED) {
    grblSetMessage("Deten el trabajo antes de subir");
    return false;
  }
  if (state.linkMode != LINK_WIFI) {
    grblSetMessage("Subir SD requiere WiFi");
    return false;
  }
  if (WiFi.status() != WL_CONNECTED) {
    grblSetError("WiFi no conectado");
    return false;
  }
  if (!boxGenerateFile()) return false;

  uploadFile = SPIFFS.open(BOX_FILE_PATH, "r");
  if (!uploadFile) {
    grblSetError("No se pudo abrir /box.nc");
    return false;
  }
  uploadFileSize = (uint32_t)uploadFile.size();
  if (uploadFileSize == 0) {
    uploadFile.close();
    grblSetError("Archivo SD vacio");
    return false;
  }

  snprintf(uploadBoundary, sizeof(uploadBoundary), "----CYDPendant%08lx",
           (unsigned long)millis());
  int headLen = snprintf(uploadHead, sizeof(uploadHead),
                         "--%s\r\n"
                         "Content-Disposition: form-data; name=\"upload\"; "
                         "filename=\"box.nc\"\r\n"
                         "Content-Type: application/octet-stream\r\n"
                         "\r\n",
                         uploadBoundary);
  int tailLen = snprintf(uploadTail, sizeof(uploadTail),
                         "\r\n--%s--\r\n", uploadBoundary);
  if (headLen <= 0 || headLen >= (int)sizeof(uploadHead) ||
      tailLen <= 0 || tailLen >= (int)sizeof(uploadTail)) {
    uploadFile.close();
    grblSetError("Error de multipart");
    return false;
  }
  uint32_t contentLen = (uint32_t)headLen + uploadFileSize + (uint32_t)tailLen;

  if (!uploadClient.connect(state.dlcIp, DLC32_HTTP_PORT, 3000)) {
    uploadClient.stop();
    uploadFile.close();
    grblSetError("No conecta HTTP DLC32");
    return false;
  }

  uploadClient.printf("POST /upload HTTP/1.1\r\n"
                      "Host: %s\r\n"
                      "Content-Type: multipart/form-data; boundary=%s\r\n"
                      "Content-Length: %lu\r\n"
                      "Connection: close\r\n"
                      "\r\n",
                      state.dlcIp, uploadBoundary,
                      (unsigned long)contentLen);
  uploadClient.print(uploadHead);

  uploadSent = 0;
  uploadRespLen = 0;
  uploadResp[0] = 0;
  lastUploadUiMs = 0;
  uploadState = UPLOAD_SENDING;
  grblSetMessage("Subiendo SD 0%");
  state.jobDirty = true;
  state.pageDirty = true;

  Serial.printf("SD upload start %s:%u size=%lu\n",
                state.dlcIp, DLC32_HTTP_PORT, (unsigned long)uploadFileSize);
  return true;
}

void uploadProcess() {
  if (uploadState == UPLOAD_SENDING) {
    if (!uploadClient.connected()) {
      uploadReadResponse();
      uploadFinish(false);
      return;
    }

    uint8_t buf[512];
    int budget = SD_UPLOAD_CHUNK;
    while (budget > 0 && uploadFile.available()) {
      size_t want = sizeof(buf);
      if (want > (size_t)budget) want = (size_t)budget;
      size_t n = uploadFile.read(buf, want);
      if (n == 0) break;

      size_t written = 0;
      while (written < n) {
        size_t w = uploadClient.write(buf + written, n - written);
        if (w == 0) {
          uploadReadResponse();
          uploadFinish(false);
          return;
        }
        written += w;
        uploadSent += (uint32_t)w;
        budget -= (int)w;
        if (budget <= 0) break;
      }
    }

    if (!uploadFile.available()) {
      uploadFile.close();
      uploadClient.print(uploadTail);
      uploadState = UPLOAD_RESPONSE;
      uploadRespStartMs = millis();
    }

    if (millis() - lastUploadUiMs >= 250) {
      lastUploadUiMs = millis();
      unsigned int pct = uploadFileSize
                             ? (unsigned int)((uint64_t)uploadSent * 100ULL /
                                              uploadFileSize)
                             : 100;
      char msg[48];
      snprintf(msg, sizeof(msg), "Subiendo SD %u%%", pct);
      grblSetMessage(msg);
      state.jobDirty = true;
    }
  } else if (uploadState == UPLOAD_RESPONSE) {
    uploadReadResponse();

    if (strstr(uploadResp, "\"status\"") != nullptr &&
        strstr(uploadResp, "}") != nullptr) {
      uploadFinish(strstr(uploadResp, "\"status\":\"Ok\"") != nullptr);
      return;
    }
    if (!uploadClient.connected()) {
      uploadFinish(strstr(uploadResp, "\"status\":\"Ok\"") != nullptr);
      return;
    }
    if (millis() - uploadRespStartMs > SD_UPLOAD_TIMEOUT_MS) {
      uploadReadResponse();
      uploadFinish(false);
      return;
    }
  }
}
