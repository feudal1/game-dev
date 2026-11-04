fx_version 'cerulean'
game 'gta5'

description 'Local companion freeroam spawn point'
resource_type 'map' { gameTypes = { ['basic-gamemode'] = true } }
map 'map.lua'
client_script 'starter.lua'

dependencies { 'mapmanager', 'spawnmanager', 'basic-gamemode' }
