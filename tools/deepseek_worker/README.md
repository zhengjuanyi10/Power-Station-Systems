# DeepSeek AI 代理

这个 Worker 用来给网页监控页调用 DeepSeek，避免把 API Key 写进 ESP32 固件或网页源码。

## 推荐模型

默认使用 `deepseek-v4-flash`，这是当前 DeepSeek API 的便宜档，适合本项目三四行短分析。

## 部署步骤

1. 在 Cloudflare Workers 新建一个 Worker。
2. 将 `worker.js` 内容复制进去。
3. 在 Worker 的环境变量/Secrets 中添加：
   - `DEEPSEEK_API_KEY`：DeepSeek API Key
   - `DEEPSEEK_MODEL`：可选，默认 `deepseek-v4-flash`
4. 部署后得到类似下面的地址：
   - `https://xxx.workers.dev`
5. 将 `main/web/index.html` 里的 `AI_PROXY_URL` 改成这个 Worker 地址，再重新烧录或 OTA 更新固件。

## 安全提醒

`AI_PROXY_URL` 只能写代理地址，不能写 DeepSeek API Key。  
API Key 不要写进 `main/web/index.html`，也不要写进 ESP32 固件。  
如果 Key 已经发到聊天记录、截图或公开仓库，正式演示前建议重新生成一个新的 Key。
