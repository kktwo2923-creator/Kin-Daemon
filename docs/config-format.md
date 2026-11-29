# 配置文件书写格式（Json/config*.json）

适用：`Json/config.json` 与 `Json/config_<SoC>.json`（打包时复制为模块 `config.json` / `config/*.json`）。

- 标准 JSON（无注释、无尾逗号），UTF-8 **无 BOM**，换行 **LF**，文件末尾一个换行
- 缩进 **4 空格**（不用 Tab）；对象/数组每个元素独占一行，空对象/数组写 `{}` / `[]`
- 分隔：`"key": value`（冒号后一个空格、冒号前无空格），逗号放行尾
- 中文等非 ASCII 字符原样写（不转义成 `\uXXXX`）
- 键顺序：以 `config_8E5.json` 为模板；`config.json` 独有的键（如 `Function.AutoMode` 下的 `enable…veto_temp`）放在该对象中模板键之前
- 等价于 `json.dumps(obj, indent=4, ensure_ascii=False) + "\n"`；可用 `verify/config-format-tool.py <Json目录>` 一键格式化（只改格式，自带语义相等断言）
- Kinetic 自带解析器（`include/Json/json.hpp`）把空白、`:`、`,` 都当分隔符跳过，键按名字查找，格式与键顺序不影响解析结果；值的类型/写法（如 `"true"`、`"0-7"` 等字符串）不要随格式化改动
- `perapp_powermode.txt` 不是 JSON：`包名 模式` 每行一条，空格分隔，`#` 开头为注释
- 升级安装时 customize.sh 会保留用户已有的 `/sdcard/Android/Kin/config.json`，格式统一只影响新装/选型用的模板
