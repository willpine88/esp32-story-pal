# esp32-story-pal

Máy kể chuyện cổ tích điều khiển bằng giọng nói cho bé 5+ tuổi trên Waveshare ESP32-S3-Touch-LCD-1.85B.

## Thành phần

- `backend/`: Story Backend (FastAPI + Docker + SQLite + YouTube Safe Resolver + Edge TTS giọng Bé Thỏ + OTA Manager + Parent Web UI tiếng Việt).
  - Cổng mặc định trên máy `dev`: `8420` (`http://dev.local:8420` / `http://192.168.88.237:8420`).
  - Cài dịch vụ nhận giọng nói [Cohere cục bộ](docs/local-voice.md), sao chép `backend/.env.example` thành `backend/.env` (`chmod 600`), điền `DEVICE_TOKEN`, sau đó chạy `docker compose up -d --build`.
  - Chạy kiểm thử: `cd backend && pytest -v`.
