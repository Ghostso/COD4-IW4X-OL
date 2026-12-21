with open(r"_e1_regression\恶性病毒禁止使用\src\game_server\EngineBindings.cpp", "r", encoding="utf-8") as f:
    text = f.read()

pos = text.find("stage=function_prefixes")
if pos != -1:
    print(text[pos:pos+2500])
