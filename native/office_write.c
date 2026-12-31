/* Bounded Office Open XML export. Only package paths and relationships below
   are emitted. User input always goes into text nodes or checked decimals. */
#include "seed.h"
#include "miniz.h"

#define PKG "http://schemas.openxmlformats.org/package/2006/"
#define OFFICE "http://schemas.openxmlformats.org/officeDocument/2006/relationships"
#define WORD "http://schemas.openxmlformats.org/wordprocessingml/2006/main"
#define SHEET "http://schemas.openxmlformats.org/spreadsheetml/2006/main"
#define DRAW "http://schemas.openxmlformats.org/drawingml/2006/main"
#define SLIDE "http://schemas.openxmlformats.org/presentationml/2006/main"
#define MIME "application/vnd.openxmlformats-officedocument."
#define RELS "<Relationships xmlns=\"" PKG "relationships\">"
#define PPT_NS " xmlns:p=\"" SLIDE "\" xmlns:a=\"" DRAW "\" xmlns:r=\"" OFFICE "\""
#define PRES "presentationml."
#define XML_MAX (1024u*1024u)

typedef struct {
    mz_zip_archive zip;
    char *xml;
    size_t used, cap;
    int error;
} OfficeZip;

/* Reuse a single XML buffer, even for a presentation with many parts. */
static void bytes(OfficeZip *z,const char *s,size_t len) {
    size_t cap;
    char *tmp;
    if(!len || z->error) return;
    if(len>XML_MAX-z->used) {z->error=1; return;}
    if(z->used+len>z->cap) {
        cap=z->cap ? z->cap : 2048;
        while(cap<z->used+len) cap*=2;
        tmp=realloc(z->xml,cap);
        if(!tmp) {z->error=1; return;}
        z->xml=tmp;
        z->cap=cap;
    }
    memcpy(z->xml+z->used,s,len);
    z->used+=len;
}
static void put(OfficeZip *z,const char *s) { bytes(z,s,strlen(s)); }
static void num(OfficeZip *z,int n) {
    char buf[16];
    wsprintfA(buf,"%d",n);
    put(z,buf);
}
static void part(OfficeZip *z,const char *name,const char *end) {
    put(z,end);
    if(!z->error && !mz_zip_writer_add_mem(&z->zip,name,z->xml,z->used,MZ_BEST_SPEED))
        z->error=1;
    z->used=0;
}

static void text_node(OfficeZip *z,const char *s) {
    const char *start=s,*replacement;
    for(;*s;s++) {
        if(*s=='&') replacement="&amp;";
        else if(*s=='<') replacement="&lt;";
        else if(*s=='>') replacement="&gt;";
        else continue;
        bytes(z,start,s-start);
        put(z,replacement);
        start=s+1;
    }
    bytes(z,start,s-start);
}

/* In Word, tabs are run elements. Avoid creating a text element between
   consecutive tabs in a large pasted table. */
static void word_text(OfficeZip *z,char *s) {
    char *tab;
    do {
        tab=strchr(s,'\t');
        if(tab) *tab=0;
        if(*s) {
            put(z,"<w:t xml:space=\"preserve\">");
            text_node(z,s);
            put(z,"</w:t>");
        }
        if(tab) {
            put(z,"<w:tab/>");
            s=tab+1;
        }
    } while(tab);
}

/* The caller owns a writable copy. A final newline terminates the last line. */
static char *next_line(char **p) {
    char *s=*p,*end=s;
    if(!*s) return NULL;
    while(*end && *end!='\n' && *end!='\r') end++;
    if(*end) {
        int cr=(*end=='\r');
        *end++=0;
        if(cr && *end=='\n') end++;
    }
    *p=end;
    return s;
}
static void rel(OfficeZip *z,int id,const char *kind,const char *target) {
    put(z,"<Relationship Id=\"rId"); num(z,id);
    put(z,"\" Type=\"" OFFICE "/"); put(z,kind);
    put(z,"\" Target=\""); put(z,target); put(z,"\"/>");
}
static void override_type(OfficeZip *z,const char *name,const char *type) {
    put(z,"<Override PartName=\"/"); put(z,name);
    put(z,"\" ContentType=\"" MIME); put(z,type); put(z,"+xml\"/>");
}
static void begin_types(OfficeZip *z,const char *main_path,const char *type) {
    put(z,RELS);
    rel(z,1,"officeDocument",main_path);
    part(z,"_rels/.rels","</Relationships>");
    put(z,"<Types xmlns=\"" PKG "content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>");
    override_type(z,main_path,type);
}

static int document(OfficeZip *z,char *s) {
    int n=0;
    char *line;
    begin_types(z,"word/document.xml","wordprocessingml.document.main");
    override_type(z,"word/styles.xml","wordprocessingml.styles");
    part(z,"[Content_Types].xml","</Types>");
    put(z,RELS);
    rel(z,1,"styles","styles.xml");
    part(z,"word/_rels/document.xml.rels","</Relationships>");
    part(z,"word/styles.xml",
        "<w:styles xmlns:w=\"" WORD "\">"
        "<w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\"><w:name w:val=\"Normal\"/>"
        "<w:pPr><w:spacing w:after=\"140\" w:line=\"330\" w:lineRule=\"auto\"/></w:pPr>"
        "<w:rPr><w:rFonts w:ascii=\"Arial\" w:hAnsi=\"Arial\" w:eastAsia=\"SimSun\"/>"
        "<w:color w:val=\"24364A\"/><w:sz w:val=\"23\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Title\"><w:name w:val=\"Title\"/>"
        "<w:basedOn w:val=\"Normal\"/><w:next w:val=\"Normal\"/>"
        "<w:pPr><w:keepNext/><w:pBdr><w:bottom w:val=\"single\" w:sz=\"14\" w:space=\"9\" "
        "w:color=\"16877F\"/></w:pBdr><w:spacing w:after=\"360\"/></w:pPr>"
        "<w:rPr><w:b/><w:color w:val=\"173653\"/><w:sz w:val=\"40\"/></w:rPr></w:style></w:styles>");
    put(z,"<w:document xmlns:w=\"" WORD "\"><w:body>");
    while((line=next_line(&s))!=NULL) {
        if(++n>1024 || z->error) return 0;
        put(z,"<w:p>");
        if(n==1) put(z,"<w:pPr><w:pStyle w:val=\"Title\"/></w:pPr>");
        put(z,"<w:r>");
        word_text(z,line);
        put(z,"</w:r></w:p>");
    }
    part(z,"word/document.xml",
        "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/>"
        "<w:pgMar w:top=\"1440\" w:right=\"1440\" w:bottom=\"1440\" w:left=\"1440\" "
        "w:header=\"720\" w:footer=\"720\" w:gutter=\"0\"/></w:sectPr></w:body></w:document>");
    return !z->error;
}

/* Preserve leading-zero codes, long identifiers and formulas as plain text. */
static int decimal_cell(const char *s) {
    int digits=0;
    if(*s=='-') s++;
    if(*s=='0' && s[1]>='0' && s[1]<='9') return 0;
    while(*s>='0' && *s<='9') {digits++; s++;}
    if(!digits) return 0;
    if(*s=='.') {
        s++;
        if(!*s) return 0;
        while(*s>='0' && *s<='9') {digits++; s++;}
    }
    return !*s && digits<=15;
}
static void cell_ref(OfficeZip *z,int c,int r) {
    char name[3];
    int i=0;
    if(c>26) name[i++]=(char)('A'+(c-1)/26-1);
    name[i++]=(char)('A'+(c-1)%26);
    name[i]=0;
    put(z,name);
    num(z,r);
}
static int workbook(OfficeZip *z,char *s) {
    int row=0,col,cells=0,cols=0;
    char *field,*next;
    begin_types(z,"xl/workbook.xml","spreadsheetml.sheet.main");
    override_type(z,"xl/worksheets/sheet1.xml","spreadsheetml.worksheet");
    override_type(z,"xl/styles.xml","spreadsheetml.styles");
    part(z,"[Content_Types].xml","</Types>");
    put(z,RELS);
    rel(z,1,"worksheet","worksheets/sheet1.xml");
    rel(z,2,"styles","styles.xml");
    part(z,"xl/_rels/workbook.xml.rels","</Relationships>");
    part(z,"xl/workbook.xml","<workbook xmlns=\"" SHEET "\" xmlns:r=\"" OFFICE "\">"
        "<bookViews><workbookView/></bookViews>"
        "<sheets><sheet name=\"Sheet1\" sheetId=\"1\" r:id=\"rId1\"/></sheets></workbook>");
    part(z,"xl/styles.xml","<styleSheet xmlns=\"" SHEET "\">"
        "<fonts count=\"2\"><font><name val=\"Arial\"/><sz val=\"11\"/><color rgb=\"FF24364A\"/></font>"
        "<font><name val=\"Arial\"/><b/><sz val=\"11\"/><color rgb=\"FFFFFFFF\"/></font></fonts>"
        "<fills count=\"4\"><fill><patternFill patternType=\"none\"/></fill>"
        "<fill><patternFill patternType=\"gray125\"/></fill>"
        "<fill><patternFill patternType=\"solid\"><fgColor rgb=\"FF173653\"/></patternFill></fill>"
        "<fill><patternFill patternType=\"solid\"><fgColor rgb=\"FFEFF5F8\"/></patternFill></fill></fills>"
        "<borders count=\"1\"><border><left/><right/><top/><bottom/><diagonal/></border></borders>"
        "<cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs>"
        "<cellXfs count=\"3\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\"/>"
        "<xf numFmtId=\"0\" fontId=\"1\" fillId=\"2\" borderId=\"0\" xfId=\"0\" applyFont=\"1\" "
        "applyFill=\"1\" applyAlignment=\"1\"><alignment vertical=\"center\"/></xf>"
        "<xf numFmtId=\"0\" fontId=\"0\" fillId=\"3\" borderId=\"0\" xfId=\"0\" applyFill=\"1\"/></cellXfs>"
        "<cellStyles count=\"1\"><cellStyle name=\"Normal\" xfId=\"0\" builtinId=\"0\"/></cellStyles></styleSheet>");
    put(z,"<worksheet xmlns=\"" SHEET "\"><sheetViews><sheetView workbookViewId=\"0\">"
        "<pane ySplit=\"1\" topLeftCell=\"A2\" activePane=\"bottomLeft\" state=\"frozen\"/>"
        "</sheetView></sheetViews><sheetFormatPr defaultColWidth=\"20\" defaultRowHeight=\"19\"/>"
        "<sheetData>");
    while((field=next_line(&s))!=NULL) {
        if(++row>1024 || z->error) return 0;
        put(z,"<row r=\""); num(z,row);
        put(z,row==1 ? "\" ht=\"25\" customHeight=\"1\">" : "\">");
        col=0;
        do {
            if(++col>128 || ++cells>8192) return 0;
            next=strchr(field,'\t');
            if(next) *next++=0;
            put(z,"<c r=\""); cell_ref(z,col,row);
            put(z,row==1 ? "\" s=\"1\"" : row%2 ? "\" s=\"2\"" : "\"");
            if(row>1 && decimal_cell(field)) {
                put(z,"><v>"); put(z,field); put(z,"</v></c>");
            } else {
                put(z," t=\"inlineStr\"><is>");
                put(z,*field==' ' || (*field && field[strlen(field)-1]==' ') ?
                    "<t xml:space=\"preserve\">" : "<t>");
                text_node(z,field);
                put(z,"</t></is></c>");
            }
            field=next;
        } while(field);
        if(col>cols) cols=col;
        put(z,"</row>");
    }
    put(z,"</sheetData><autoFilter ref=\"A1:");
    cell_ref(z,cols,row);
    part(z,"xl/worksheets/sheet1.xml","\"/></worksheet>");
    return !z->error;
}

/* The shared blank layout, master and theme allow new slides to be added
   in an editor. The two visible shapes also carry their own formatting. */
#define GROUP "<p:spTree><p:nvGrpSpPr><p:cNvPr id=\"1\" name=\"\"/><p:cNvGrpSpPr/>" \
    "<p:nvPr/></p:nvGrpSpPr><p:grpSpPr/>"
#define LAYOUT "ppt/slideLayouts/slideLayout1.xml"
#define MASTER "ppt/slideMasters/slideMaster1.xml"
#define THEME "ppt/theme/theme1.xml"
#define FILL "<a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill>"
#define LINE_STYLE "<a:ln w=\"12700\">" FILL "</a:ln>"
#define EFFECT "<a:effectStyle><a:effectLst/></a:effectStyle>"
#define PPT_FONTS "<a:latin typeface=\"Arial\"/><a:ea typeface=\"SimSun\"/><a:cs typeface=\"Arial\"/>"

static void slide_template(OfficeZip *z) {
    part(z,LAYOUT,"<p:sldLayout" PPT_NS " type=\"blank\" preserve=\"1\">"
        "<p:cSld name=\"Blank\">" GROUP "</p:spTree></p:cSld></p:sldLayout>");
    put(z,RELS);
    rel(z,1,"slideMaster","../slideMasters/slideMaster1.xml");
    part(z,"ppt/slideLayouts/_rels/slideLayout1.xml.rels","</Relationships>");
    part(z,MASTER,"<p:sldMaster" PPT_NS "><p:cSld>" GROUP "</p:spTree></p:cSld>"
        "<p:clrMap bg1=\"lt1\" tx1=\"dk1\" bg2=\"lt2\" tx2=\"dk2\" accent1=\"accent1\" "
        "accent2=\"accent2\" accent3=\"accent3\" accent4=\"accent4\" accent5=\"accent5\" "
        "accent6=\"accent6\" hlink=\"hlink\" folHlink=\"folHlink\"/>"
        "<p:sldLayoutIdLst><p:sldLayoutId id=\"2147483649\" r:id=\"rId1\"/></p:sldLayoutIdLst>"
        "</p:sldMaster>");
    put(z,RELS);
    rel(z,1,"slideLayout","../slideLayouts/slideLayout1.xml");
    rel(z,2,"theme","../theme/theme1.xml");
    part(z,"ppt/slideMasters/_rels/slideMaster1.xml.rels","</Relationships>");
    part(z,THEME,"<a:theme xmlns:a=\"" DRAW "\" name=\"Slate\"><a:themeElements>"
        "<a:clrScheme name=\"Slate\"><a:dk1><a:srgbClr val=\"24364A\"/></a:dk1>"
        "<a:lt1><a:srgbClr val=\"FFFFFF\"/></a:lt1><a:dk2><a:srgbClr val=\"173653\"/></a:dk2>"
        "<a:lt2><a:srgbClr val=\"EFF5F8\"/></a:lt2>"
        "<a:accent1><a:srgbClr val=\"16877F\"/></a:accent1><a:accent2><a:srgbClr val=\"155788\"/></a:accent2>"
        "<a:accent3><a:srgbClr val=\"E39B38\"/></a:accent3><a:accent4><a:srgbClr val=\"59539D\"/></a:accent4>"
        "<a:accent5><a:srgbClr val=\"52796F\"/></a:accent5><a:accent6><a:srgbClr val=\"BA5147\"/></a:accent6>"
        "<a:hlink><a:srgbClr val=\"0066AA\"/></a:hlink><a:folHlink><a:srgbClr val=\"632A7E\"/></a:folHlink>"
        "</a:clrScheme><a:fontScheme name=\"Default\"><a:majorFont>" PPT_FONTS "</a:majorFont>"
        "<a:minorFont>" PPT_FONTS "</a:minorFont></a:fontScheme>"
        "<a:fmtScheme name=\"Default\"><a:fillStyleLst>" FILL FILL FILL "</a:fillStyleLst>"
        "<a:lnStyleLst>" LINE_STYLE LINE_STYLE LINE_STYLE "</a:lnStyleLst>"
        "<a:effectStyleLst>" EFFECT EFFECT EFFECT "</a:effectStyleLst>"
        "<a:bgFillStyleLst>" FILL FILL FILL "</a:bgFillStyleLst></a:fmtScheme>"
        "</a:themeElements></a:theme>");
}

static void slide_shape(OfficeZip *z,char **lines,int n,int title) {
    int i;
    put(z,"<p:sp><p:nvSpPr>");
    put(z,title ?
        "<p:cNvPr id=\"2\" name=\"Title\"/><p:cNvSpPr/><p:nvPr><p:ph type=\"title\"/></p:nvPr>" :
        "<p:cNvPr id=\"3\" name=\"Body\"/><p:cNvSpPr txBox=\"1\"/><p:nvPr/>");
    put(z,"</p:nvSpPr><p:spPr><a:xfrm>");
    put(z,title ?
        "<a:off x=\"0\" y=\"0\"/><a:ext cx=\"12192000\" cy=\"1350000\"/>" :
        "<a:off x=\"0\" y=\"1670000\"/><a:ext cx=\"12192000\" cy=\"4860000\"/>");
    put(z,"</a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom>");
    put(z,title ? "<a:solidFill><a:srgbClr val=\"173653\"/></a:solidFill>" : "<a:noFill/>");
    put(z,"<a:ln><a:noFill/></a:ln></p:spPr><p:txBody>"
        "<a:bodyPr lIns=\"750000\" rIns=\"750000\" wrap=\"square\" anchor=\"");
    put(z,title ? "ctr" : "t");
    put(z,"\"><a:normAutofit/></a:bodyPr><a:lstStyle/>");
    for(i=0;i<n;i++) {
        put(z,"<a:p><a:pPr><a:spcAft><a:spcPts val=\"");
        num(z,title ? 0 : n<=8 ? 900 : n<=12 ? 400 : 180);
        put(z,"\"/></a:spcAft></a:pPr><a:r><a:rPr lang=\"zh-CN\" sz=\"");
        num(z,title ? 3100 : n<=8 ? 2200 : n<=12 ? 1850 : 1550);
        put(z,title ? "\" b=\"1\"><a:solidFill><a:srgbClr val=\"FFFFFF\"/>" :
            "\"><a:solidFill><a:srgbClr val=\"24364A\"/>");
        put(z,"</a:solidFill>" PPT_FONTS "</a:rPr><a:t>");
        text_node(z,lines[i]);
        put(z,"</a:t></a:r></a:p>");
    }
    put(z,"</p:txBody></p:sp>");
}

static int presentation(OfficeZip *z,char *s) {
    char *lines[16],*line,name[64];
    int n=0,count=0,i;
    for(;;) {
        line=next_line(&s);
        if(line && strcmp(line,"---")) {
            if(n==16) return 0;
            lines[n++]=line;
            continue;
        }
        if(!n || ++count>32 || z->error) return 0;
        put(z,"<p:sld" PPT_NS "><p:cSld><p:bg><p:bgPr><a:solidFill><a:srgbClr val=\"FFFFFF\"/>"
            "</a:solidFill></p:bgPr></p:bg>" GROUP);
        slide_shape(z,lines,1,1);
        if(n>1) slide_shape(z,lines+1,n-1,0);
        wsprintfA(name,"ppt/slides/slide%d.xml",count);
        part(z,name,"</p:spTree></p:cSld></p:sld>");
        put(z,RELS);
        rel(z,1,"slideLayout","../slideLayouts/slideLayout1.xml");
        wsprintfA(name,"ppt/slides/_rels/slide%d.xml.rels",count);
        part(z,name,"</Relationships>");
        n=0;
        if(!line) break;
    }
    begin_types(z,"ppt/presentation.xml",PRES "presentation.main");
    override_type(z,MASTER,PRES "slideMaster");
    override_type(z,LAYOUT,PRES "slideLayout");
    override_type(z,THEME,"theme");
    for(i=1;i<=count;i++) {
        wsprintfA(name,"ppt/slides/slide%d.xml",i);
        override_type(z,name,PRES "slide");
    }
    part(z,"[Content_Types].xml","</Types>");
    put(z,RELS);
    rel(z,1,"slideMaster","slideMasters/slideMaster1.xml");
    for(i=1;i<=count;i++) {
        wsprintfA(name,"slides/slide%d.xml",i);
        rel(z,i+1,"slide",name);
    }
    part(z,"ppt/_rels/presentation.xml.rels","</Relationships>");
    put(z,"<p:presentation" PPT_NS "><p:sldMasterIdLst>"
        "<p:sldMasterId id=\"2147483648\" r:id=\"rId1\"/></p:sldMasterIdLst><p:sldIdLst>");
    for(i=1;i<=count;i++) {
        put(z,"<p:sldId id=\""); num(z,i+255);
        put(z,"\" r:id=\"rId"); num(z,i+1); put(z,"\"/>");
    }
    part(z,"ppt/presentation.xml","</p:sldIdLst>"
        "<p:sldSz cx=\"12192000\" cy=\"6858000\" type=\"screen16x9\"/>"
        "<p:notesSz cx=\"6858000\" cy=\"9144000\"/></p:presentation>");
    slide_template(z);
    return !z->error;
}

int office_create(const char *kind,const char *content,void **data,size_t *size) {
    OfficeZip z;
    size_t len;
    char *copy;
    int ok=0;
    if(!data || !size) return 0;
    *data=NULL;
    *size=0;
    if(!kind || !content) return 0;
    for(len=0;content[len];len++) {
        unsigned char c=(unsigned char)content[len];
        if(len>=24u*1024u || (c<32 && c!='\r' && c!='\n' && c!='\t')) return 0;
    }
    if(!utf8_valid(content,(int)len) || strstr(content,"\xef\xbf\xbe") ||
       strstr(content,"\xef\xbf\xbf")) return 0;
    if(!strncmp(content,"\xef\xbb\xbf",3)) content+=3;
    if(!*content || !(copy=dupstr(content))) return 0;
    memset(&z,0,sizeof(z));
    if(mz_zip_writer_init_heap(&z.zip,0,4096)) {
        if(!strcmp(kind,"docx")) ok=document(&z,copy);
        else if(!strcmp(kind,"xlsx")) ok=workbook(&z,copy);
        else if(!strcmp(kind,"pptx")) ok=presentation(&z,copy);
        if(ok) ok=mz_zip_writer_finalize_heap_archive(&z.zip,data,size);
        mz_zip_writer_end(&z.zip);
    }
    free(z.xml);
    free(copy);
    return ok;
}
