import json
import socket

CODE = r'''
import unreal
task = unreal.AssetImportTask()
task.filename = r"E:/code/game-dev/sifu/assets/SM_Gun.fbx"
task.destination_path = "/Game/Characters/MainChar/W/Props"
task.automated = True
task.replace_existing = True
task.save = True
opts = unreal.FbxImportUI()
opts.import_mesh = True
opts.import_as_skeletal = False
opts.import_materials = True
opts.import_textures = True
task.options = opts
unreal.AssetToolsHelpers.get_asset_tools().import_asset_tasks([task])
imported = unreal.EditorAssetLibrary.load_asset("/Game/Characters/MainChar/W/Props/SM_Gun")
unreal.EditorAssetLibrary.save_directory("/Game/Characters", only_if_is_dirty=False, recursive=True)
unreal.EditorLoadingAndSavingUtils.save_dirty_packages(True, True)
result = "imported=" + str(imported is not None)
'''

s = socket.create_connection(("127.0.0.1", 8070), timeout=600)
s.send(json.dumps({"code": CODE}).encode())
s.settimeout(600)
try:
    out = s.recv(65536)
    print(out.decode("utf-8", "replace"))
except Exception as e:
    print("recv error:", e)
s.close()
