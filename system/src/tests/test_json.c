/* JSON 解析回归测试：正常取值、UTF-8/代理对、截断输入不越界 */
#include <stdio.h>
#include <string.h>

#include "../jspk/json.h"

static int fails;

static void check(int ok, const char *what)
{
    if (ok) return;
    printf("FAIL: %s\n", what);
    fails++;
}

int main(void)
{
    jval_t *v = json_parse("{\"a\":1,\"b\":[true,false,null],\"c\":\"x\",\"d\":-2.5}");
    check(v != NULL, "parse object");
    if (v) {
        check(json_int(json_get(v, "a"), 0) == 1, "int value");
        check(json_len(json_get(v, "b")) == 3, "array length");
        check(json_bool(json_at(json_get(v, "b"), 0), 0) == 1, "true");
        check(json_bool(json_at(json_get(v, "b"), 1), 1) == 0, "false");
        check(json_at(json_get(v, "b"), 2) != NULL &&
                  json_at(json_get(v, "b"), 2)->t == JNULL, "null");
        check(!strcmp(json_str(json_get(v, "c"), ""), "x"), "string value");
        check(json_int(json_get(v, "d"), 0) == -2, "negative double");
        json_free(v);
    }

    /* \u00e9 → UTF-8 C3 A9 */
    v = json_parse("\"caf\\u00e9\"");
    check(v && !strcmp(json_str(v, ""), "caf\xc3\xa9"), "unicode escape");
    json_free(v);

    /* 代理对 → U+1F600 */
    v = json_parse("\"\\ud83d\\ude00\"");
    check(v && !strcmp(json_str(v, ""), "\xf0\x9f\x98\x80"), "surrogate pair");
    json_free(v);

    /* 源文本本来就是 UTF-8，必须原样透传 */
    v = json_parse("\"中文\"");
    check(v && !strcmp(json_str(v, ""), "中文"), "utf-8 passthrough");
    json_free(v);

    /* 转义控制字符 */
    v = json_parse("\"a\\n\\t\\\"b\"");
    check(v && !strcmp(json_str(v, ""), "a\n\t\"b"), "control escapes");
    json_free(v);

    /* 截断输入：旧实现在结尾反斜杠/半个 \\u 上会读过 NUL */
    check(json_parse("\"abc\\") == NULL, "reject trailing backslash");
    check(json_parse("\"abc\\u12") == NULL, "reject short unicode escape");
    check(json_parse("\"abc") == NULL, "reject unterminated string");
    check(json_parse("{\"a\":") == NULL, "reject truncated object");
    check(json_parse("") == NULL, "reject empty input");
    check(json_parse("[1,]") == NULL, "reject trailing comma");

    /* 嵌套过深直接拒绝，避免递归栈溢出 */
    char deep[256];
    size_t n = 0;
    for (int i = 0; i < 70; i++) deep[n++] = '[';
    for (int i = 0; i < 70; i++) deep[n++] = ']';
    deep[n] = '\0';
    check(json_parse(deep) == NULL, "reject deep nesting");

    if (fails) {
        printf("%d failure(s)\n", fails);
        return 1;
    }
    printf("OK json\n");
    return 0;
}
