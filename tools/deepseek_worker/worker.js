/*
 * Cloudflare Worker proxy for the power-station web AI assistant.
 *
 * Secrets required:
 *   DEEPSEEK_API_KEY = your DeepSeek API key
 *
 * Optional variables:
 *   DEEPSEEK_MODEL = deepseek-v4-flash
 */

const DEFAULT_MODEL = 'deepseek-v4-flash';

function corsHeaders() {
  return {
    'Access-Control-Allow-Origin': '*',
    'Access-Control-Allow-Methods': 'POST, OPTIONS',
    'Access-Control-Allow-Headers': 'Content-Type',
    'Access-Control-Max-Age': '86400'
  };
}

function jsonResponse(payload, status = 200) {
  return Response.json(payload, {
    status,
    headers: corsHeaders()
  });
}

function taskInstruction(task, question) {
  const common =
    '你是一个户外电源嵌入式项目的网页分析助手。' +
    '只根据用户提供的JSON摘要分析，不编造没有提供的数据。' +
    '输出中文，最多4行，每行尽量短。' +
    '只给分析和建议，不直接要求执行危险操作。';

  if (task === 'battery') {
    return common + '重点分析电池健康、SOC可信度、电压/温度风险、是否需要完整充放电校准。';
  }
  if (task === 'report') {
    return common + '生成今日使用情况简报，说明发电量、使用量、峰值、净能量变化和一句结论。';
  }
  if (task === 'energy') {
    return common + '给出能源管理建议，包括是否建议降低负载、开启散热、继续输出或等待充电。';
  }
  if (task === 'fault') {
    return common + '根据告警和离线数据做故障诊断，按优先级给3条以内排查建议。';
  }
  return common + '回答用户问题：' + (question || '请根据当前数据进行简短分析。');
}

export default {
  async fetch(request, env) {
    if (request.method === 'OPTIONS') {
      return new Response(null, { headers: corsHeaders() });
    }
    if (request.method === 'GET') {
      return jsonResponse({
        ok: true,
        service: 'power-station-ai-proxy',
        model: env.DEEPSEEK_MODEL || DEFAULT_MODEL,
        keyConfigured: !!env.DEEPSEEK_API_KEY
      });
    }
    if (request.method !== 'POST') {
      return new Response('Use POST', { status: 405, headers: corsHeaders() });
    }
    if (!env.DEEPSEEK_API_KEY) {
      return jsonResponse({
        error: 'DEEPSEEK_API_KEY is not configured',
        stage: 'worker-secret'
      }, 500);
    }

    let body;
    try {
      body = await request.json();
    } catch (err) {
      return jsonResponse({
        error: 'Invalid JSON request body',
        detail: String(err && err.message ? err.message : err),
        stage: 'request-json'
      }, 400);
    }

    const task = String(body.task || 'report');
    const question = String(body.question || '');
    const summary = body.summary || {};
    const model = env.DEEPSEEK_MODEL || DEFAULT_MODEL;

    let upstream;
    try {
      upstream = await fetch('https://api.deepseek.com/chat/completions', {
        method: 'POST',
        headers: {
          'Content-Type': 'application/json',
          Authorization: `Bearer ${env.DEEPSEEK_API_KEY}`
        },
        body: JSON.stringify({
          model,
        temperature: 0.4,
        max_tokens: 1000,
        thinking: { type: 'disabled' },
        messages: [
          { role: 'system', content: taskInstruction(task, question) },
          { role: 'user', content: JSON.stringify(summary) }
        ]
        })
      });
    } catch (err) {
      return jsonResponse({
        error: 'DeepSeek upstream request failed',
        detail: String(err && err.message ? err.message : err),
        stage: 'upstream-fetch'
      }, 502);
    }

    const rawText = await upstream.text();
    let data = {};
    try {
      data = rawText ? JSON.parse(rawText) : {};
    } catch (err) {
      return jsonResponse({
        error: 'DeepSeek returned non-JSON response',
        detail: rawText.slice(0, 300),
        stage: 'upstream-json'
      }, 502);
    }

    if (!upstream.ok) {
      return jsonResponse({
        error: data.error || data,
        stage: 'upstream-status',
        upstreamStatus: upstream.status,
        model
      }, upstream.status);
    }

    const message = data.choices?.[0]?.message || {};
    const text = message.content || '';
    if (!text.trim()) {
      return jsonResponse({
        error: 'DeepSeek returned an empty final answer',
        stage: 'empty-content',
        model,
        finishReason: data.choices?.[0]?.finish_reason || null,
        hasReasoning: !!message.reasoning_content,
        usage: data.usage || null
      }, 502);
    }

    return jsonResponse({
      model,
      text: text.trim(),
      usage: data.usage || null
    });
  }
};
