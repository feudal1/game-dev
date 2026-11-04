fx_version 'cerulean'
game 'gta5'
lua54 'yes'

author 'feudal'
description 'AI 陪玩人物：GPT 驱动的本地 ped（纯客户端，配 brain/ 大脑服务使用）'
version '0.1.0'

shared_scripts {
    'config.lua',
}

server_scripts {
    'server.lua',
}

client_scripts {
    'client/state.lua',
    'client/brain.lua',
    'client/main.lua',
}

ui_page 'html/index.html'

files {
    'html/index.html',
}
