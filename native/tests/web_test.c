#include "../seed.h"

char *web_check(const char *html);
char *web_preview(const char *html);

static int report_contains(const char *html,const char *expected)
{
    char *report=web_check(html);
    int ok=report && strlen(report)<4096 && strstr(report,expected)!=NULL;
    free(report);
    return ok;
}

int web_test(void)
{
    static const char valid[]=
        "<!DOCTYPE html><html lang='zh-CN'><head><meta charset=UTF-8>"
        "<META content=\"width=device-width,initial-scale=1\" NAME=viewport>"
        "<title>首页</title><style>div > div { color: red }</style></head>"
        "<body><img data-label='>' alt='' src='photo.jpg'><br>"
        "<!-- <div> --><script>if (a < b) test('<span>');</script>"
        "<textarea><img></textarea><ul><li>A<li>B</ul></body></html>";
    char *preview;
    int saved=use_english,ok;
    use_english=1;
    ok=report_contains(valid,"OK") &&
       report_contains("<body>\r\n<img title='alt=x'>","L2  Missing image alt") &&
       report_contains("<main><b></main>","Unclosed tag <b>") &&
       report_contains("<script>foo()","Unclosed tag <script>") &&
       report_contains("<html lang=''>","Set lang") &&
       report_contains("<title> </title>","Missing page title") &&
       report_contains("<!--","Unclosed comment") &&
       report_contains("<img src='a>","Unclosed tag or quote") &&
       report_contains("</b>","Unexpected closing tag") &&
       report_contains("<img><img><img><img><img><img><img><img>"
                       "<img><img><img><img><img><img><img><img>","First 16");
    use_english=0;
    ok=ok && report_contains(valid,"OK") && report_contains("","缺少页面标题");
    preview=web_preview("<HEAD><title>Hidden</title></HEAD><body>"
        "<h2>Hello &amp; &#x4e2d;&#25991;</h2><style>h2{}</style><!-- hidden -->"
        "<script>if(x<2) alert(1)</script><ul><li>A<br>B</li></ul>"
        "<table><tr><th>One</th><th>Two</th></tr></table>"
        "<p><img alt='Photo &gt; 1'></p><pre>x\n y</pre></body>");
    ok=ok && preview && !strcmp(preview,"## Hello & 中文\r\n- A\r\nB\r\nOne | Two\r\n[Photo > 1]\r\nx\r\n y");
    free(preview);
    use_english=saved;
    return ok;
}
