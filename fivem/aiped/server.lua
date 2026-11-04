-- 服务器侧 HTTP 中继：FiveM 客户端脚本没有 PerformHttpRequest（scheduler.lua 中它是
-- isDuplicityVersion（服务器）专属），客户端状态经事件发到这里，由 FXServer 转发
-- 到 game-buddy 的 8809 口（与本机同 127.0.0.1），返回再 TriggerClientEvent 回客户端。
RegisterNetEvent('aiped:http', function(payload)
    local src = source
    local body = json.encode(payload or {})
    PerformHttpRequest(Config.BrainUrl, function(status, respBody)
        TriggerClientEvent('aiped:httpResponse', src, { status = status, body = respBody })
    end, 'POST', body, { ['Content-Type'] = 'application/json' })
end)
