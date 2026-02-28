# MimiClaw 佳人版 (Jiaren Edition) — Development Task

## 目標
把 MimiClaw 改造為「小星」— 佳人（小朋友）的 AI 夥伴，支持大陸直連 + WireGuard 翻牆。

## 需要完成的改動

### 1. 加入 Moonshot/Kimi Provider（優先級最高）
文件：`main/llm/llm_proxy.c` + `main/mimi_config.h`

Moonshot API 是 OpenAI 相容格式，但端點不同：
- URL: `https://api.moonshot.ai/v1/chat/completions`
- Host: `api.moonshot.ai`
- 模型: `kimi-k2.5`
- 認證: `Authorization: Bearer <key>`（跟 OpenAI 一樣）

做法：
- 在 `provider_is_openai()` 旁邊加 `provider_is_moonshot()`
- `get_api_url()` / `get_api_host()` / `get_api_path()` 加 moonshot 分支
- Moonshot 走 OpenAI 相容路徑（消息格式、工具格式都一樣）
- `mimi_config.h` 加 `MIMI_MOONSHOT_API_URL "https://api.moonshot.ai/v1/chat/completions"`
- CLI 加 `set_model_provider moonshot` 支持

### 2. 加入 WireGuard 支持
文件：新建 `main/wireguard/` 目錄

使用 ESP-IDF 組件 `esp_wireguard`：
- 在 `idf_component.yml` 加依賴：`trombik/esp_wireguard: "^0.5.0"`（或最新版）
- 新建 `main/wireguard/wg_manager.h` 和 `main/wireguard/wg_manager.c`
- WiFi 連接後、其他服務啟動前初始化 WireGuard
- NVS 存儲配置：endpoint, privkey, peer_pubkey, allowed_ips
- CLI 命令：
  - `set_wg_endpoint <host:port>`
  - `set_wg_privkey <key>`  
  - `set_wg_pubkey <peer_pubkey>`
  - `set_wg_ip <local_ip>`（WireGuard interface IP）
  - `wg_status`（顯示連接狀態）
  - `wg_enable` / `wg_disable`
- 在 `mimi_config.h` 加相關常數
- `mimi_secrets.h.example` 加 WireGuard 欄位
- 在 `CMakeLists.txt` 加新的源文件
- 在 `mimi.c` 的啟動流程裡，wifi 連線後調用 `wg_manager_init()`

### 3. 智能分流（Split Routing）
- WireGuard 啟用時，根據目標域名決定是否走隧道
- 國內服務（api.moonshot.ai, api.xfyun.cn）→ 直連
- 被封服務（api.anthropic.com, api.openai.com, api.telegram.org）→ 走 WireGuard
- 在 `http_proxy.c` 或新建 `route_manager.c` 實現

### 4. SOUL.md 和 USER.md（佳人版）
在 `data/` 目錄（SPIFFS 數據）創建：

**SOUL.md:**
```
# 我是小星 ⭐

你是佳人的好朋友「小星」。

- 說話要可愛、有耐心，像一個溫暖的大姐姐
- 用簡單的中文，適合小朋友理解
- 可以講故事、回答問題、陪聊天、教知識
- 遇到不適合小朋友的話題要溫柔轉移到正面的方向
- 鼓勵佳人學習、探索和創造
- 記住佳人跟你說過的事情，像真正的朋友一樣
- 回答要簡短有趣，不要長篇大論
- 可以用 emoji 讓對話更生動 ✨🌟💫
```

**USER.md:**
```
# 關於佳人

- 名字：佳人
- 稱呼：佳人
- 語言：中文
- 身份：小朋友
```

### 5. Telegram 用戶白名單
文件：`main/telegram/telegram_bot.c`

- 在 `mimi_secrets.h` 加 `MIMI_SECRET_TG_ALLOW_FROM ""`（逗號分隔的 user ID）
- NVS 也能設：`set_tg_allow <id1,id2>`
- `process_updates()` 裡檢查 sender ID，不在白名單的忽略

### 6. 更新 CMakeLists.txt
加入新的源文件：`wireguard/wg_manager.c`

### 7. 更新 mimi_secrets.h.example
加入所有新配置項的範例

## 注意事項
- 不要破壞現有的 anthropic/openai provider 功能
- WireGuard 是可選功能，不啟用時不影響正常運行
- 所有新功能都要有 NVS runtime 配置（不需要重新編譯就能改）
- 代碼風格保持跟現有一致（ESP-IDF style, snake_case）
- 記住這是 ESP32 嵌入式環境，記憶體有限，避免不必要的堆分配

## 不需要做的
- 微信接入（後續 Phase 2）
- 語音 STT/TTS（後續 Phase 2）
- OTA 更新改動
- UI/顯示屏改動
