#include "html.h"
#include "test.h"

#include <stdlib.h>

static char *to_text(const char *s)
{
    return html_to_text(s, strlen(s));
}

#define CHECK_TEXT(in, expected) do { \
    char *t_ = to_text(in); \
    CHECK_STR(t_, expected); \
    free(t_); \
} while (0)

static void test_find(void)
{
    const char *s = "abc<div class=\"x\">hello</div>";
    const char *end = s + strlen(s);
    CHECK(html_find(s, end, "div") == s + 4);
    CHECK(html_find(s, end, "hello") == s + 18);
    CHECK(html_find(s, end, "zzz") == NULL);
    CHECK(html_find(s, s + 5, "div") == NULL);
    CHECK(html_find(s, s + 7, "div") == s + 4);
    CHECK(html_find(s, end, "") == NULL);
    CHECK(html_find(NULL, end, "a") == NULL);
    CHECK(html_find(s, NULL, "a") == NULL);
    CHECK(html_find("aaab", NULL, "ab") == NULL);
    const char *r = "aaab";
    CHECK(html_find(r, r + 4, "ab") == r + 2);
}

static void test_copy_after(void)
{
    const char *s = "<a href=\"/r/nintendo\" title=\"x\">";
    const char *end = s + strlen(s);
    char *v = html_copy_after(s, end, "href=\"", '"');
    CHECK_STR(v, "/r/nintendo");
    free(v);
    v = html_copy_after(s, end, "title=\"", '"');
    CHECK_STR(v, "x");
    free(v);
    CHECK(html_copy_after(s, end, "src=\"", '"') == NULL);
    CHECK(html_copy_after(s, end, "title=\"", '#') == NULL);
    v = html_copy_after(s, end, "href=\"", '/');
    CHECK_STR(v, "");
    free(v);
}

static void test_text_basic(void)
{
    CHECK_TEXT("", "");
    CHECK_TEXT("hello", "hello");
    CHECK_TEXT("  hello   world  ", "hello world");
    CHECK_TEXT("a\n\t b", "a b");
    CHECK_TEXT("<b>bold</b> and <i>italic</i>", "bold and italic");
    CHECK_TEXT("<p>one</p><p>two</p>", "one\n\ntwo");
    CHECK_TEXT("<P>one</P><P>two</P>", "one\n\ntwo");
    CHECK_TEXT("line1<br>line2<br/>line3", "line1\nline2\nline3");
    CHECK_TEXT("<div>a</div><div>b</div>", "a\nb");
    CHECK_TEXT("<ul><li>x</li><li>y</li></ul>", "\xE2\x80\xA2 x\n\xE2\x80\xA2 y");
    CHECK_TEXT("<h1>Title</h1>body", "Title\n\nbody");
    CHECK_TEXT("<p>   </p><p>x</p>", "x");
    CHECK_TEXT("text <unclosed", "text");
}

static void test_entities(void)
{
    CHECK_TEXT("a &amp; b", "a & b");
    CHECK_TEXT("&lt;tag&gt; &quot;q&quot; &apos;s&apos;", "<tag> \"q\" 's'");
    CHECK_TEXT("x&nbsp;y", "x y");
    CHECK_TEXT("&hellip;&mdash;&euro;", "\xE2\x80\xA6\xE2\x80\x94\xE2\x82\xAC");
    CHECK_TEXT("&#233;&#x20AC;&#X41;", "\xC3\xA9\xE2\x82\xAC" "A");
    CHECK_TEXT("&#128512;", "\xF0\x9F\x98\x80");
    CHECK_TEXT("&#0;", "?");
    CHECK_TEXT("&#x110000;", "?");
    CHECK_TEXT("&unknown; x", "&unknown; x");
    CHECK_TEXT("AT&T", "AT&T");
    CHECK_TEXT("a & b", "a & b");
}

static void test_text_bounds(void)
{
    const char *s = "<p>hello</p><p>world</p>";
    char *t = html_to_text(s, 12);
    CHECK_STR(t, "hello");
    free(t);
    t = html_to_text(s, 6);
    CHECK_STR(t, "hel");
    free(t);
    t = html_to_text("&amp;", 3);
    CHECK_STR(t, "&am");
    free(t);
    const char *big = "&#x1F600;&#x1F600;&#x1F600;&#x1F600;&#x1F600;&#x1F600;";
    t = to_text(big);
    CHECK(t != NULL && strlen(t) == 24);
    free(t);
}

static void test_date(void)
{
    CHECK_NUM(html_parse_date("Jan 1 1970, 00:00:00 UTC"), 0);
    CHECK_NUM(html_parse_date("Oct 14 2026, 08:38:14 UTC"), 1791967094);
    CHECK_NUM(html_parse_date("Feb 29 2024, 12:00:00 UTC"), 1709208000);
    CHECK_NUM(html_parse_date("Dec 31 1999, 23:59:59 UTC"), 946684799);
    CHECK_NUM(html_parse_date("Mar 1 2000, 00:00:00 UTC"), 951868800);
    CHECK_NUM(html_parse_date("Foo 1 2020, 00:00:00 UTC"), 0);
    CHECK_NUM(html_parse_date("anFe 1 2020, 00:00:00 UTC"), 0);
    CHECK_NUM(html_parse_date("Oct 14 2026"), 0);
    CHECK_NUM(html_parse_date(""), 0);
    CHECK_NUM(html_parse_date(NULL), 0);
}

TEST_MAIN(test_find, test_copy_after, test_text_basic, test_entities, test_text_bounds, test_date)
