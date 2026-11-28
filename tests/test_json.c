#include "json.h"
#include "test.h"

#include <stdlib.h>

static void test_scalars(void)
{
    JVal *v = json_parse("42");
    CHECK(v && v->type == J_NUM);
    if (v) CHECK_NUM(v->num, 42);
    json_free(v);

    v = json_parse("  -3.5e2 ");
    CHECK(v && v->type == J_NUM);
    if (v) CHECK_NUM(v->num, -350);
    json_free(v);

    v = json_parse("true");
    CHECK(v && v->type == J_BOOL && v->b);
    json_free(v);

    v = json_parse("false");
    CHECK(v && v->type == J_BOOL && !v->b);
    json_free(v);

    v = json_parse("null");
    CHECK(v && v->type == J_NULL);
    json_free(v);

    v = json_parse("\"hello\"");
    CHECK(v && v->type == J_STR);
    if (v) CHECK_STR(v->str, "hello");
    json_free(v);
}

static void test_object(void)
{
    const char *src =
        "{\"id\":\"abc\",\"score\":1234,\"ratio\":0.97,\"over_18\":true,"
        "\"stickied\":false,\"media\":null,\"nested\":{\"x\":{\"y\":\"deep\"}}}";
    JVal *v = json_parse(src);
    CHECK(v && v->type == J_OBJ);
    CHECK_STR(json_str(v, "id", NULL), "abc");
    CHECK_NUM(json_num(v, "score", 0), 1234);
    CHECK_NUM(json_num(v, "ratio", 0), 0.97);
    CHECK(json_bool(v, "over_18", false));
    CHECK(!json_bool(v, "stickied", true));
    CHECK(json_get(v, "media") && json_get(v, "media")->type == J_NULL);
    CHECK_STR(json_str(json_get(json_get(v, "nested"), "x"), "y", NULL), "deep");
    CHECK_STR(json_str(v, "missing", "def"), "def");
    CHECK_STR(json_str(v, "score", "def"), "def");
    CHECK_NUM(json_num(v, "id", -1), -1);
    CHECK(json_bool(v, "id", true));
    json_free(v);
}

static void test_array(void)
{
    JVal *v = json_parse("[ 1 , \"two\" , [3] , {} , [] ]");
    CHECK(v && v->type == J_ARR);
    CHECK(json_idx(v, 0) && json_idx(v, 0)->type == J_NUM);
    CHECK(json_idx(v, 1) && json_idx(v, 1)->type == J_STR);
    CHECK(json_idx(v, 2) && json_idx(v, 2)->type == J_ARR);
    CHECK(json_idx(v, 3) && json_idx(v, 3)->type == J_OBJ && !json_idx(v, 3)->child);
    CHECK(json_idx(v, 4) && json_idx(v, 4)->type == J_ARR && !json_idx(v, 4)->child);
    CHECK(json_idx(v, 5) == NULL);
    CHECK(json_idx(json_idx(v, 2), 0) && json_idx(json_idx(v, 2), 0)->num == 3);
    json_free(v);
}

static void test_wrong_types(void)
{
    JVal *arr = json_parse("[1]");
    JVal *obj = json_parse("{\"a\":1}");
    CHECK(json_get(arr, "a") == NULL);
    CHECK(json_idx(obj, 0) == NULL);
    CHECK(json_get(NULL, "a") == NULL);
    CHECK(json_idx(NULL, 0) == NULL);
    CHECK_STR(json_str(NULL, "a", "d"), "d");
    CHECK_NUM(json_num(NULL, "a", 7), 7);
    CHECK(json_bool(NULL, "a", true));
    json_free(arr);
    json_free(obj);
    json_free(NULL);
}

static void test_escapes(void)
{
    JVal *v = json_parse("\"a\\\"b\\\\c\\/d\\n\\t\\r\\b\\f\"");
    CHECK(v && v->type == J_STR);
    if (v) CHECK_STR(v->str, "a\"b\\c/d\n\t\r\b\f");
    json_free(v);

    v = json_parse("\"\\u00e9\\u20AC\\u0041\"");
    if (v) CHECK_STR(v->str, "\xC3\xA9\xE2\x82\xAC" "A");
    CHECK(v != NULL);
    json_free(v);

    v = json_parse("\"\\ud83d\\ude00\"");
    if (v) CHECK_STR(v->str, "\xF0\x9F\x98\x80");
    CHECK(v != NULL);
    json_free(v);

    v = json_parse("\"\\ud83dx\"");
    if (v) CHECK_STR(v->str, "\xEF\xBF\xBDx");
    CHECK(v != NULL);
    json_free(v);

    v = json_parse("\"\\ude00\"");
    if (v) CHECK_STR(v->str, "\xEF\xBF\xBD");
    CHECK(v != NULL);
    json_free(v);

    v = json_parse("\"\\uZZZZ\"");
    if (v) CHECK(v->str[0] == '?');
    CHECK(v != NULL);
    json_free(v);

    v = json_parse("\"\\u12\"");
    if (v) CHECK(v->str[0] == '?');
    CHECK(v != NULL);
    json_free(v);

    v = json_parse("{\"cl\\u00e9\":1}");
    CHECK_NUM(json_num(v, "cl\xC3\xA9", 0), 1);
    json_free(v);
}

static void test_invalid(void)
{
    const char *bad[] = {
        NULL, "", "   ", "{", "[", "\"abc", "\"abc\\", "{\"a\"}", "{\"a\":}", "{\"a\":1,}",
        "{a:1}", "[1,]", "[1 2]", "tru", "nul", "fals", "{\"a\":1 \"b\":2}", "-", "]", "}",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        JVal *v = json_parse(bad[i]);
        if (v) fprintf(stderr, "accepted invalid input #%zu: %s\n", i, bad[i]);
        CHECK(v == NULL);
        json_free(v);
    }
}

static void test_depth_limit(void)
{
    size_t n = 100000;
    char *s = malloc(2 * n + 1);
    CHECK(s != NULL);
    if (!s) return;
    memset(s, '[', n);
    memset(s + n, ']', n);
    s[2 * n] = '\0';
    CHECK(json_parse(s) == NULL);

    n = 200;
    memset(s, '[', n);
    memset(s + n, ']', n);
    s[2 * n] = '\0';
    JVal *v = json_parse(s);
    CHECK(v != NULL);
    json_free(v);
    free(s);
}

static void test_truncations(void)
{
    const char *src =
        "{\"kind\":\"Listing\",\"data\":{\"after\":\"t3_x\",\"children\":[{\"kind\":\"t3\","
        "\"data\":{\"title\":\"Caf\\u00e9 \\ud83d\\ude00\",\"score\":-12,\"is_video\":true,"
        "\"preview\":{\"images\":[{\"source\":{\"url\":\"https://i.redd.it/a.jpg\",\"width\":640}}]}}}]}}";
    JVal *full = json_parse(src);
    CHECK(full != NULL);
    JVal *post = json_get(json_idx(json_get(json_get(full, "data"), "children"), 0), "data");
    CHECK_STR(json_str(post, "title", NULL), "Caf\xC3\xA9 \xF0\x9F\x98\x80");
    CHECK_NUM(json_num(post, "score", 0), -12);
    CHECK(json_bool(post, "is_video", false));
    JVal *srcimg = json_get(json_idx(json_get(json_get(post, "preview"), "images"), 0), "source");
    CHECK_STR(json_str(srcimg, "url", NULL), "https://i.redd.it/a.jpg");
    json_free(full);

    size_t len = strlen(src);
    for (size_t i = 0; i < len; i++) {
        char *cut = malloc(i + 1);
        memcpy(cut, src, i);
        cut[i] = '\0';
        JVal *v = json_parse(cut);
        CHECK(v == NULL || v->type != J_OBJ);
        json_free(v);
        free(cut);
    }
}

TEST_MAIN(test_scalars, test_object, test_array, test_wrong_types, test_escapes,
          test_invalid, test_depth_limit, test_truncations)
