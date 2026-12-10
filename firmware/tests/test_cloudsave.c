/* vmufile_model.h (VMU entry, VMS/VMI/DCI) and cloudsync_model.h (sync decisions, WebDAV, Google Drive) */
#include <stdio.h>
#include <stdlib.h>
#include "../vmufile_model.h"
#include "../cloudsync_model.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

int main(void) {
    /* ---- the directory entry ---- */
    uint8_t d[32] = { 0x33, 0x00, 0xC7, 0x00, 'S','O','N','I','C','A','D','V','2','_','_','_',
                      0x20, 0x01, 0x07, 0x14, 0x21, 0x05, 0x33, 0x05, 0x0A, 0x00, 0x00, 0x00, 0, 0, 0, 0 };
    vf_dirent_t e;
    CHECK(vf_dirent_parse(d, &e) && e.type == 0x33 && e.first == 199 && e.blocks == 10 && e.hdr_off == 0);
    CHECK(e.year == 2001 && e.month == 7 && e.day == 14 && e.hour == 21 && e.min == 5 && e.sec == 33 && e.wday == 5);
    uint8_t d2[32]; vf_dirent_build(&e, d2); CHECK(!memcmp(d, d2, 32));
    char key[24]; vf_key(&e, key, sizeof key); CHECK(!strcmp(key, "SONICADV2___"));
    vf_dirent_t sp = e; memcpy(sp.name, "PSO SAVE    ", 12); vf_key(&sp, key, sizeof key); CHECK(!strcmp(key, "PSO_SAVE"));
    d[0] = 0x00; CHECK(!vf_dirent_parse(d, &e)); d[0] = 0x33; vf_dirent_parse(d, &e);

    /* ---- description from the VMS header ---- */
    static uint8_t data[10 * 512];
    memset(data, 0, sizeof data);
    memcpy(data, "SONIC ADV2      ", 16);
    memcpy(data + 16, "Sonic Adventure 2 system file   ", 32);
    char desc[40]; vf_desc(data, sizeof data, &e, desc, sizeof desc);
    CHECK(!strcmp(desc, "Sonic Adventure 2 system file"));
    memset(data + 16, ' ', 32); vf_desc(data, sizeof data, &e, desc, sizeof desc); CHECK(!strcmp(desc, "SONIC ADV2"));

    /* ---- VMI ---- */
    uint8_t vmi[VF_VMI];
    vf_vmi_build(&e, "SONICADV", "Sonic Adventure 2", NULL, 5120, vmi);
    CHECK(vmi[0] == ('S' & 'S') && vmi[1] == ('O' & 'E') && vmi[2] == ('N' & 'G') && vmi[3] == ('I' & 'A'));
    CHECK(!memcmp(vmi + 80, "SONICADV", 8) && !memcmp(vmi + 88, "SONICADV2___", 12) && vmi[104] == 0x00 && vmi[105] == 0x14);
    vf_dirent_t e2; uint32_t sz;
    CHECK(vf_vmi_parse(vmi, sizeof vmi, &e2, &sz) && sz == 5120 && e2.blocks == 10 && e2.type == 0x33 && !strcmp(e2.name, "SONICADV2___") && e2.year == 2001);
    vmi[0] ^= 1; CHECK(!vf_vmi_parse(vmi, sizeof vmi, &e2, &sz));
    vf_dirent_t g = e; g.type = 0xCC; g.copy = 0xFF;
    vf_vmi_build(&g, "MINIGAME", "", NULL, 512 * 3, vmi);
    CHECK(vmi[100] == 3 && vf_vmi_parse(vmi, sizeof vmi, &e2, &sz) && e2.type == 0xCC && e2.copy == 0xFF && e2.hdr_off == 1);

    /* ---- DCI ---- */
    for (int i = 0; i < (int)sizeof data; i++) data[i] = (uint8_t)(i * 31 + 7);
    static uint8_t dci[32 + 10 * 512];
    size_t dn = vf_dci_build(&e, data, sizeof data, dci);
    CHECK(dn == sizeof dci && dci[32] == data[3] && dci[33] == data[2] && dci[34] == data[1] && dci[35] == data[0]);
    uint8_t *back; size_t bl;
    CHECK(vf_dci_parse(dci, dn, &e2, &back, &bl) && bl == sizeof data && !memcmp(back, data, bl) && e2.blocks == 10);
    CHECK(!vf_dci_parse(dci, 100, &e2, &back, &bl));

    /* ---- which way a save moves ---- */
    cs_side_t none = { false, 0 }, a = { true, 0xA }, b = { true, 0xB }, c = { true, 0xC };
    CHECK(cs_decide(none, none, none) == CS_NOTHING);
    CHECK(cs_decide(a, none, none) == CS_UPLOAD);
    CHECK(cs_decide(none, a, none) == CS_DOWNLOAD);
    CHECK(cs_decide(a, a, none) == CS_NOTHING);
    CHECK(cs_decide(b, a, a) == CS_UPLOAD);              /* only the box played */
    CHECK(cs_decide(a, b, a) == CS_DOWNLOAD);            /* another box or a PC wrote it */
    CHECK(cs_decide(b, c, a) == CS_CONFLICT);            /* both */
    CHECK(cs_decide(b, c, none) == CS_CONFLICT);         /* never synced and different */

    /* ---- state.txt ---- */
    cs_state_t s = { 12, 1765000000u, 5120, 0xDEADBEEFu, "dcpl-1a2b3c" }, s2;
    char st[200]; size_t sl = cs_state_build(&s, st, sizeof st);
    CHECK(sl > 0 && cs_state_parse(st, sl, &s2) && s2.version == 12 && s2.time == s.time && s2.size == 5120 && s2.crc == s.crc && !strcmp(s2.box, s.box));
    const char *crlf = "dcplink-save 1\r\nversion 3\r\ncrc 0000abcd\r\nfuture-field x\r\n";
    CHECK(cs_state_parse(crlf, strlen(crlf), &s2) && s2.version == 3 && s2.crc == 0xABCD);
    CHECK(!cs_state_parse("hello", 5, &s2));
    CHECK(cs_crc32("123456789", 9) == 0xCBF43926u);

    /* ---- text helpers ---- */
    char b64[64]; cs_b64((const uint8_t *)"user:pass", 9, b64, sizeof b64); CHECK(!strcmp(b64, "dXNlcjpwYXNz"));
    cs_b64((const uint8_t *)"ab", 2, b64, sizeof b64); CHECK(!strcmp(b64, "YWI="));
    char u[128]; cs_urlenc("DC-PicoLink saves/ä+&", u, sizeof u); CHECK(!strcmp(u, "DC-PicoLink%20saves%2F%C3%A4%2B%26"));
    char ud[64]; cs_urldec("DC-PicoLink%20saves", 19, ud, sizeof ud); CHECK(!strcmp(ud, "DC-PicoLink saves"));
    const char *parts[] = { CS_ROOT, "SONICADV2___", "v0001.DCI" };
    char url[256];
    CHECK(dav_url("https://cloud.example.com/remote.php/dav/files/me/", parts, 3, false, url, sizeof url));
    CHECK(!strcmp(url, "https://cloud.example.com/remote.php/dav/files/me/DC-PicoLink%20saves/SONICADV2___/v0001.DCI"));
    CHECK(dav_url("https://nas.local/dav", parts, 1, true, url, sizeof url) && !strcmp(url, "https://nas.local/dav/DC-PicoLink%20saves/"));

    /* ---- PROPFIND answers of two server kinds ---- */
    const char *nextcloud =
        "<?xml version=\"1.0\"?>\n<d:multistatus xmlns:d=\"DAV:\" xmlns:s=\"http://sabredav.org/ns\">"
        "<d:response><d:href>/remote.php/dav/files/me/DC-PicoLink%20saves/</d:href><d:propstat><d:prop>"
        "<d:resourcetype><d:collection/></d:resourcetype></d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>"
        "<d:response><d:href>/remote.php/dav/files/me/DC-PicoLink%20saves/SONICADV2___/</d:href><d:propstat><d:prop>"
        "<d:resourcetype><d:collection/></d:resourcetype><d:getetag>&quot;65f1&quot;</d:getetag></d:prop></d:propstat></d:response>"
        "<d:response><d:href>/remote.php/dav/files/me/DC-PicoLink%20saves/readme.txt</d:href><d:propstat><d:prop>"
        "<d:resourcetype/><d:getcontentlength>42</d:getcontentlength><d:getetag>\"abc\"</d:getetag></d:prop></d:propstat></d:response>"
        "</d:multistatus>";
    dav_entry_t ent[8];
    int k = dav_parse_propfind(nextcloud, strlen(nextcloud), "/remote.php/dav/files/me/DC-PicoLink saves", ent, 8);
    CHECK(k == 2 && !strcmp(ent[0].name, "SONICADV2___") && ent[0].dir && !strcmp(ent[1].name, "readme.txt") && !ent[1].dir && ent[1].size == 42);
    const char *apache =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<D:multistatus xmlns:D=\"DAV:\" xmlns:ns0=\"DAV:\">\n"
        "<D:response xmlns:lp1=\"DAV:\">\n<D:href>/dav/DC-PicoLink%20saves/X/state.txt</D:href>\n<D:propstat>\n<D:prop>\n"
        "<lp1:resourcetype/>\n<lp1:getcontentlength>  97 </lp1:getcontentlength>\n</D:prop>\n</D:propstat>\n</D:response>\n"
        "<D:response><D:href>http://nas/dav/DC-PicoLink%20saves/X/v0002.DCI</D:href><D:propstat><D:prop><lp1:resourcetype/>"
        "<lp1:getcontentlength>5152</lp1:getcontentlength></D:prop></D:propstat></D:response></D:multistatus>";
    k = dav_parse_propfind(apache, strlen(apache), "/dav/DC-PicoLink saves/X/", ent, 8);
    CHECK(k == 2 && !strcmp(ent[0].name, "state.txt") && ent[0].size == 97 && !strcmp(ent[1].name, "v0002.DCI") && ent[1].size == 5152);

    /* ---- Google ---- */
    const char *dev = "{\n  \"device_code\": \"AH-1Ng2xyz\",\n  \"user_code\": \"GQVQ-JKEC\",\n  \"verification_url\": \"https://www.google.com/device\",\n  \"expires_in\": 1800,\n  \"interval\": 5\n}";
    gd_device_t dv;
    CHECK(gd_parse_device(dev, strlen(dev), &dv) && !strcmp(dv.user_code, "GQVQ-JKEC") && !strcmp(dv.url, "https://www.google.com/device") && dv.interval == 5);
    static gd_token_t tk;
    const char *pend = "{\"error\": \"authorization_pending\", \"error_description\": \"Precondition Required\"}";
    CHECK(gd_parse_token(pend, strlen(pend), &tk) == GD_TOK_PENDING);
    const char *slow = "{\"error\":\"slow_down\"}"; CHECK(gd_parse_token(slow, strlen(slow), &tk) == GD_TOK_SLOW);
    const char *ok = "{\"access_token\":\"ya29.a0Af\",\"expires_in\":3599,\"refresh_token\":\"1//0gR\",\"scope\":\"x\",\"token_type\":\"Bearer\"}";
    CHECK(gd_parse_token(ok, strlen(ok), &tk) == GD_TOK_OK && !strcmp(tk.access, "ya29.a0Af") && !strcmp(tk.refresh, "1//0gR") && tk.expires == 3599);
    const char *ref = "{\"access_token\":\"ya29.new\",\"expires_in\":3599,\"token_type\":\"Bearer\"}";
    CHECK(gd_parse_token(ref, strlen(ref), &tk) == GD_TOK_OK && !strcmp(tk.access, "ya29.new") && !strcmp(tk.refresh, "1//0gR"));
    char body[1024];
    CHECK(gd_body_device("123-abc.apps.googleusercontent.com", body, sizeof body));
    CHECK(!strcmp(body, "client_id=123-abc.apps.googleusercontent.com&scope=https%3A%2F%2Fwww.googleapis.com%2Fauth%2Fdrive.file"));
    CHECK(gd_body_poll("id", "s3c", "AH-1N", body, sizeof body) && strstr(body, "grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Adevice_code"));
    CHECK(gd_body_refresh("id", "s3c", "1//0gR", body, sizeof body) && strstr(body, "refresh_token=1%2F%2F0gR&grant_type=refresh_token"));
    CHECK(gd_url_find("root", "DC-PicoLink saves", true, url, sizeof url));
    CHECK(strstr(url, "q=name%3D%27DC-PicoLink%20saves%27%20and%20%27root%27%20in%20parents") && strstr(url, "mimeType%3D%27application%2Fvnd.google-apps.folder%27"));
    CHECK(gd_url_find("abc", "it's", false, url, sizeof url) && strstr(url, "it%5C%27s"));
    const char *list = "{\n \"files\": [\n  {\n   \"id\": \"1AbC\",\n   \"name\": \"state.txt\"\n  }\n ]\n}";
    char id[64]; CHECK(gd_first_id(list, strlen(list), id, sizeof id) && !strcmp(id, "1AbC"));
    const char *empty = "{\n \"files\": []\n}"; CHECK(!gd_first_id(empty, strlen(empty), id, sizeof id));
    CHECK(gd_mp_head("1AbC", "v0001.DCI", "application/octet-stream", body, sizeof body) && strstr(body, "\"parents\":[\"1AbC\"]"));

    /* folder signatures: a changed ETag or time is a changed folder */
    {
        const char *x =
            "<d:multistatus xmlns:d=\"DAV:\"><d:response><d:href>/d/R/A/</d:href><d:propstat><d:prop><d:resourcetype><d:collection/></d:resourcetype>"
            "<d:getlastmodified>Thu, 10 Dec 2026 14:00:00 GMT</d:getlastmodified><d:getetag>\"e1\"</d:getetag></d:prop></d:propstat></d:response>"
            "<d:response><d:href>/d/R/B/</d:href><d:propstat><d:prop><d:resourcetype><d:collection/></d:resourcetype></d:prop></d:propstat></d:response></d:multistatus>";
        dav_entry_t en[4];
        int kk = dav_parse_propfind(x, strlen(x), "/d/R", en, 4);
        CHECK(kk == 2 && !strcmp(en[0].mod, "Thu, 10 Dec 2026 14:00:00 GMT") && dav_sig(&en[0]) != 0 && dav_sig(&en[1]) == 0);
        uint32_t s1 = dav_sig(&en[0]); strcpy(en[0].etag, "\"e2\""); CHECK(dav_sig(&en[0]) != s1);
    }
    /* Drive's changes */
    {
        const char *ch = "{\n \"newStartPageToken\": \"4711\",\n \"changes\": [\n  {\n   \"removed\": false,\n   \"file\": {\n    \"name\": \"state.txt\",\n    \"parents\": [\n     \"1KeyFolder\"\n    ]\n   }\n  },\n"
                         "  {\"removed\": false, \"file\": {\"name\": \"SONICADV2___\", \"parents\": [\"1Root\"]}},\n  {\"removed\": true}\n ]\n}";
        gd_change_t g[8]; char nx[64], ns[64];
        int kk = gd_parse_changes(ch, strlen(ch), g, 8, nx, sizeof nx, ns, sizeof ns);
        CHECK(kk == 2 && !strcmp(g[0].name, "state.txt") && !strcmp(g[0].parent, "1KeyFolder") && !strcmp(g[1].name, "SONICADV2___") && !strcmp(g[1].parent, "1Root"));
        CHECK(!nx[0] && !strcmp(ns, "4711"));
        const char *pg = "{\"nextPageToken\":\"99\",\"changes\":[]}";
        CHECK(gd_parse_changes(pg, strlen(pg), g, 8, nx, sizeof nx, ns, sizeof ns) == 0 && !strcmp(nx, "99"));
        CHECK(gd_parse_changes("{\"error\":1}", 11, g, 8, nx, sizeof nx, ns, sizeof ns) == -1);
    }
    printf("cloudsave: ok\n");
    return 0;
}
