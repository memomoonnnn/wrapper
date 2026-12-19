#include "lite.h"
#include "session_status.h"
#include "ttml_utils.h"
#include "cJSON.h"
#include "logger.h"
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <vector>
#include <regex>
#include <fstream>
#include <string>
#include <mutex>

/* ---- dlopen-based libcurl wrapper ---- */
struct CurlApi {
    using init_t = void* (*)();
    using cleanup_t = void (*)(void*);
    using setopt_t = int (*)(void*, int, ...);
    using perform_t = int (*)(void*);
    using getinfo_t = int (*)(void*, int, ...);
    using slist_append_t = void* (*)(void*, const char*);
    using slist_free_all_t = void (*)(void*);

    void* lib = nullptr;
    init_t init = nullptr;
    cleanup_t cleanup = nullptr;
    setopt_t setopt = nullptr;
    perform_t perform = nullptr;
    getinfo_t getinfo = nullptr;
    slist_append_t slist_append = nullptr;
    slist_free_all_t slist_free_all = nullptr;
};

static const CurlApi& getCurlApi() {
    static CurlApi api;
    static std::once_flag once;
    std::call_once(once, []() {
        api.lib = dlopen("libcurl.so", RTLD_LAZY | RTLD_LOCAL);
        if (!api.lib) {
            LOG_WARN("failed to dlopen libcurl.so: %s", dlerror());
            return;
        }
        api.init = (CurlApi::init_t)dlsym(api.lib, "curl_easy_init");
        api.cleanup = (CurlApi::cleanup_t)dlsym(api.lib, "curl_easy_cleanup");
        api.setopt = (CurlApi::setopt_t)dlsym(api.lib, "curl_easy_setopt");
        api.perform = (CurlApi::perform_t)dlsym(api.lib, "curl_easy_perform");
        api.getinfo = (CurlApi::getinfo_t)dlsym(api.lib, "curl_easy_getinfo");
        api.slist_append = (CurlApi::slist_append_t)dlsym(api.lib, "curl_slist_append");
        api.slist_free_all = (CurlApi::slist_free_all_t)dlsym(api.lib, "curl_slist_free_all");
    });
    return api;
}

CurlEasy::CurlEasy() : handle(nullptr), ok(false) {
    const CurlApi& api = getCurlApi();
    if (!api.init) {
        if (api.lib) LOG_WARN("curl_easy_init not found");
        return;
    }
    handle = api.init();
    ok = (handle != nullptr);
}

CurlEasy::~CurlEasy() {
    if (handle) {
        const CurlApi& api = getCurlApi();
        if (api.cleanup) api.cleanup(handle);
    }
}

bool CurlEasy::setOptStr(int opt, const char* str) {
    if (!handle) return false;
    const CurlApi& api = getCurlApi();
    return api.setopt && api.setopt(handle, opt, str) == 0;
}

bool CurlEasy::setOptLong(int opt, long val) {
    if (!handle) return false;
    const CurlApi& api = getCurlApi();
    return api.setopt && api.setopt(handle, opt, val) == 0;
}

bool CurlEasy::setOptPtr(int opt, void* ptr) {
    if (!handle) return false;
    const CurlApi& api = getCurlApi();
    return api.setopt && api.setopt(handle, opt, ptr) == 0;
}

bool CurlEasy::perform() {
    if (!handle) return false;
    const CurlApi& api = getCurlApi();
    return api.perform && api.perform(handle) == 0;
}

long CurlEasy::getResponseCode() {
    if (!handle) return -1;
    const CurlApi& api = getCurlApi();
    if (!api.getinfo) return -1;
    long code = 0;
    api.getinfo(handle, CURLINFO_RESPONSE_CODE, &code);
    return code;
}

CurlSlist::~CurlSlist() {
    if (list) {
        const CurlApi& api = getCurlApi();
        if (api.slist_free_all) api.slist_free_all(list);
    }
}

void CurlSlist::append(const char* str) {
    const CurlApi& api = getCurlApi();
    if (api.slist_append) list = api.slist_append(list, str);
}

/* ---- Write callback: append to string ---- */
static size_t writeCallback(char* data, size_t size, size_t nmemb, void* userp) {
    size_t total = size * nmemb;
    auto* str = (std::string*)userp;
    str->append(data, total);
    return total;
}

// Never allow diagnostics to weaken certificate validation.
static bool apply_tls(CurlEasy& curl, long connectTimeoutMs = 5000L) {
    return curl.setOptLong(CURLOPT_NOSIGNAL, 1L)
        && curl.setOptLong(CURLOPT_CONNECTTIMEOUT_MS, connectTimeoutMs)
        && curl.setOptLong(CURLOPT_SSL_VERIFYPEER, 1L)
        && curl.setOptLong(CURLOPT_SSL_VERIFYHOST, 2L)
        && curl.setOptStr(CURLOPT_CAINFO, get_ca_bundle());
}

/* TLS 1.3 first: some networks reset the default handshake for hosts such
 * as music.apple.com while 1.3 passes.  The curl_easy_perform hook retries
 * the transfer with the default handshake when 1.3 is refused; --tls selects
 * the mode (auto / 1.3 / default). */
static bool performRequest(CurlEasy& curl, long connectTimeoutMs = 5000L) {
    if (!apply_tls(curl, connectTimeoutMs)) return false;
    if (g_tls_mode != TLS_MODE_DEFAULT) {
        curl.setOptLong(CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_3);
    }
    return curl.perform();
}

const char* AppleApi::verifySession(const std::string& devToken, const std::string& musicToken) {
    if (musicToken.empty()) return "login_required";
    if (devToken.empty()) return "unknown";
    CurlEasy curl;
    if (!curl.ok) return "unknown";
    std::string response;
    CurlSlist headers;
    headers.append(("Authorization: Bearer " + devToken).c_str());
    headers.append(("Music-User-Token: " + musicToken).c_str());
    headers.append("Origin: https://music.apple.com");
    if (!curl.setOptStr(CURLOPT_URL, "https://api.music.apple.com/v1/me/storefront") ||
        !curl.setOptPtr(CURLOPT_HTTPHEADER, headers.list) ||
        !curl.setOptPtr(CURLOPT_WRITEFUNCTION, (void*)&writeCallback) ||
        !curl.setOptPtr(CURLOPT_WRITEDATA, &response) ||
        !curl.setOptLong(CURLOPT_TIMEOUT_MS, 4000L) || !performRequest(curl, 3000L)) {
        return "unknown";
    }
    return storefront_auth_state(curl.getResponseCode(), response);
}

/* ---- Token management (base_dir-aware, atomic writes) ---- */
void TokenCache::load() {
    std::string path = (base_dir.empty() ? "data" : base_dir) + "/token_cache.json";
    std::ifstream f(path);
    if (!f) return;
    std::string content((std::istreambuf_iterator<char>(f)),
                         std::istreambuf_iterator<char>());
    cJSON* root = cJSON_Parse(content.c_str());
    if (!root) return;
    cJSON* dev = cJSON_GetObjectItemCaseSensitive(root, "dev_token");
    cJSON* music = cJSON_GetObjectItemCaseSensitive(root, "music_token");
    cJSON* storefront = cJSON_GetObjectItemCaseSensitive(root, "storefront_id");
    if (cJSON_IsString(dev)) dev_token = dev->valuestring;
    if (cJSON_IsString(music)) music_token = music->valuestring;
    if (cJSON_IsString(storefront)) storefront_id = storefront->valuestring;
    loaded = !dev_token.empty() || !music_token.empty();
    cJSON_Delete(root);
    if (loaded)
        LOG_INFO("token cache loaded");
}

void TokenCache::save() {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "dev_token", dev_token.c_str());
    cJSON_AddStringToObject(root, "music_token", music_token.c_str());
    cJSON_AddStringToObject(root, "storefront_id", storefront_id.c_str());
    char* printed = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!printed) {
        LOG_WARN("failed to serialize token cache");
        return;
    }

    std::string path = (base_dir.empty() ? "data" : base_dir) + "/token_cache.json";
    std::string tmp = path + ".tmp";
    FILE* fp = fopen(tmp.c_str(), "w");
    if (!fp) {
        LOG_WARN("failed to write token cache");
        cJSON_free(printed);
        return;
    }
    fwrite(printed, 1, strlen(printed), fp);
    fclose(fp);
    cJSON_free(printed);

    if (rename(tmp.c_str(), path.c_str()) != 0) {
        LOG_WARN("failed to replace token cache");
        remove(tmp.c_str());
        return;
    }
    LOG_INFO("token cache saved");
}

TokenCache g_tokens;

/* ---- Dev token scraping (from music.apple.com) ---- */
std::string AppleApi::getDevToken() {
    CurlEasy curl;
    if (!curl.ok) return "";

    std::string html;
    curl.setOptStr(CURLOPT_URL, "https://music.apple.com");
    curl.setOptPtr(CURLOPT_WRITEFUNCTION, (void*)&writeCallback);
    curl.setOptPtr(CURLOPT_WRITEDATA, &html);
    curl.setOptLong(CURLOPT_FOLLOWLOCATION, 1L);
    curl.setOptLong(CURLOPT_TIMEOUT_MS, 15000L);
    curl.setOptStr(CURLOPT_USERAGENT, "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36");
    curl.setOptStr(CURLOPT_ACCEPT_ENCODING, "");
    if (!performRequest(curl)) { LOG_WARN("devtoken: fetch music.apple.com failed"); return ""; }
    LOG_DEBUG("devtoken: html size=%zu", html.size());

    std::regex jsRe("/assets/index~[^/]+\\.js");
    std::smatch match;
    if (!std::regex_search(html, match, jsRe)) { LOG_WARN("devtoken: no js asset in html"); return ""; }
    std::string jsPath = match.str();

    std::string js;
    CurlEasy jsCurl;
    if (!jsCurl.ok) return "";
    jsCurl.setOptStr(CURLOPT_URL, ("https://music.apple.com" + jsPath).c_str());
    jsCurl.setOptPtr(CURLOPT_WRITEFUNCTION, (void*)&writeCallback);
    jsCurl.setOptPtr(CURLOPT_WRITEDATA, &js);
    jsCurl.setOptLong(CURLOPT_FOLLOWLOCATION, 1L);
    jsCurl.setOptLong(CURLOPT_TIMEOUT_MS, 15000L);
    jsCurl.setOptStr(CURLOPT_ACCEPT_ENCODING, "");
    if (!performRequest(jsCurl)) { LOG_WARN("devtoken: fetch js failed"); return ""; }
    LOG_DEBUG("devtoken: js size=%zu", js.size());

    std::regex tokenRe("eyJ[A-Za-z0-9-_=]+\\.[A-Za-z0-9-_=]+\\.[A-Za-z0-9-_=]+");
    std::smatch tokenMatch;
    if (!std::regex_search(js, tokenMatch, tokenRe)) { LOG_WARN("devtoken: no JWT in js"); return ""; }
    LOG_DEBUG("developer token received");
    return tokenMatch.str();
}

/* ---- Lyrics ---- */
/* syllable=true  -> word-timed TTML from /syllable-lyrics
 * syllable=false -> line-timed TTML converted in-wrapper from the syllable
 *                   response (Apple's /lyrics endpoint output) */
std::string AppleApi::getLyrics(const std::string& adamId,
                                  const std::string& region,
                                  const std::string& language,
                                  bool syllable,
                                  const std::string& script,
                                  const std::string& devToken,
                                  const std::string& musicToken) {
    CurlEasy curl;
    if (!curl.ok) return "";

    /* Always request the word-timed /syllable-lyrics endpoint; for the
       line-timed form we convert locally (identical to /lyrics). */
    std::string url = strfmt(
        "https://amp-api.music.apple.com/v1/catalog/%s/songs/%s/syllable-lyrics"
        "?l[lyrics]=%s&extend=ttmlLocalizations&l[script]=%s",
        region.c_str(), adamId.c_str(),
        language.c_str(),
        script.empty() ? "en-Latn" : script.c_str());

    std::string resp;
    curl.setOptStr(CURLOPT_URL, url.c_str());
    curl.setOptPtr(CURLOPT_WRITEFUNCTION, (void*)&writeCallback);
    curl.setOptPtr(CURLOPT_WRITEDATA, &resp);
    curl.setOptLong(CURLOPT_TIMEOUT_MS, 15000L);
    curl.setOptStr(CURLOPT_USERAGENT, "Music/5.7 Android/10 model/Pixel6GR1YH build/1234 (dt:66)");

    CurlSlist headers;
    headers.append(strfmt("Authorization: Bearer %s", devToken.c_str()).c_str());
    headers.append(strfmt("media-user-token: %s", musicToken.c_str()).c_str());
    headers.append("Origin: https://music.apple.com");
    curl.setOptPtr(CURLOPT_HTTPHEADER, headers.list);

    if (!performRequest(curl)) { LOG_WARN("lyrics curl perform failed"); return ""; }
    long lstatus = curl.getResponseCode();
    if (lstatus != 200 && lstatus != 0) {
        LOG_WARN("lyrics http status=%ld", lstatus);
        return "";
    }

    cJSON* root = cJSON_Parse(resp.c_str());
    if (!root) { LOG_WARN("lyrics bad json"); return ""; }
    std::string lyrics;
    cJSON* errors = cJSON_GetObjectItemCaseSensitive(root, "errors");
    if (errors && cJSON_GetArraySize(errors) > 0) {
        cJSON_Delete(root);
        LOG_WARN("lyrics API errors");
        return "";
    }
    cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (cJSON_IsArray(data) && cJSON_GetArraySize(data) > 0) {
        cJSON* first = cJSON_GetArrayItem(data, 0);
        cJSON* attrs = cJSON_GetObjectItemCaseSensitive(first, "attributes");
        cJSON* ttml = cJSON_GetObjectItemCaseSensitive(attrs, "ttmlLocalizations");
        if (cJSON_IsString(ttml) && cJSON_GetStringValue(ttml)) {
            std::string raw = ttml->valuestring;
            if (syllable) {
                lyrics = raw;
            } else {
                /* convert word-timed syllable TTML to the line-timed form
                   that Apple's /lyrics endpoint returns */
                lyrics = syllableTtmlToPlain(raw);
            }
        }
        if (lyrics.empty() && !syllable) {
            /* some tracks only expose plain-text lyrics */
            cJSON* text = cJSON_GetObjectItemCaseSensitive(attrs, "text");
            if (cJSON_IsString(text)) lyrics = text->valuestring;
        }
    }
    cJSON_Delete(root);
    return lyrics;
}

/* ---- WebPlayback ---- */
std::string AppleApi::getWebPlayback(const std::string& adamId,
                                      const std::string& devToken,
                                      const std::string& musicToken) {
    CurlEasy curl;
    if (!curl.ok) return "";

    cJSON* req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "salableAdamId", adamId.c_str());
    char* printed = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    std::string postBody = printed ? printed : "";
    if (printed) cJSON_free(printed);
    std::string resp;
    curl.setOptStr(CURLOPT_URL, "https://play.music.apple.com/WebObjects/MZPlay.woa/wa/webPlayback");
    curl.setOptPtr(CURLOPT_WRITEFUNCTION, (void*)&writeCallback);
    curl.setOptPtr(CURLOPT_WRITEDATA, &resp);
    curl.setOptLong(CURLOPT_TIMEOUT_MS, 15000L);
    curl.setOptStr(CURLOPT_POSTFIELDS, postBody.c_str());
    curl.setOptLong(CURLOPT_POST, 1L);

    CurlSlist headers;
    /* The webPlayback endpoint requires the media dev token in the
       Authorization header plus the account's music user token. Omitting
       Authorization makes Apple reject the request with
       {"failureType":"2002","customerMessage":"Your session has ended..."}. */
    headers.append(strfmt("Authorization: Bearer %s", devToken.c_str()).c_str());
    headers.append(strfmt("X-Apple-Music-User-Token: %s", musicToken.c_str()).c_str());
    headers.append("Content-Type: application/json");
    headers.append("User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0 Safari/537.36");
    curl.setOptPtr(CURLOPT_HTTPHEADER, headers.list);

    if (!performRequest(curl)) { LOG_WARN("webplayback curl perform failed"); return ""; }
    long wstatus = curl.getResponseCode();
    if (wstatus != 200 && wstatus != 0) {
        LOG_WARN("webplayback http status=%ld", wstatus);
        return "";
    }

    cJSON* root = cJSON_Parse(resp.c_str());
    if (!root) { LOG_WARN("webplayback bad json"); return ""; }
    std::string m3u8;

    cJSON* failureType = cJSON_GetObjectItemCaseSensitive(root, "failureType");
    if (cJSON_IsString(failureType)) {
        LOG_WARN("webplayback rejected");
        cJSON_Delete(root);
        return "";
    }

    cJSON* errors = cJSON_GetObjectItemCaseSensitive(root, "errors");
    if (errors && cJSON_GetArraySize(errors) > 0) {
        cJSON_Delete(root);
        LOG_WARN("webplayback API errors");
        return "";
    }

    cJSON* songList = cJSON_GetObjectItemCaseSensitive(root, "songList");
    if (cJSON_IsArray(songList) && cJSON_GetArraySize(songList) > 0) {
        cJSON* first = cJSON_GetArrayItem(songList, 0);
        cJSON* hls = cJSON_GetObjectItemCaseSensitive(first, "hls-playlist-url");
        if (cJSON_IsString(hls)) m3u8 = hls->valuestring;

        if (m3u8.empty()) {
            cJSON* assets = cJSON_GetObjectItemCaseSensitive(first, "assets");
            if (cJSON_IsArray(assets)) {
                int n = cJSON_GetArraySize(assets);
                for (int i = 0; i < n; i++) {
                    cJSON* asset = cJSON_GetArrayItem(assets, i);
                    cJSON* flavor = cJSON_GetObjectItemCaseSensitive(asset, "flavor");
                    if (cJSON_IsString(flavor) && strcmp(flavor->valuestring, "28:ctrp256") == 0) {
                        cJSON* url = cJSON_GetObjectItemCaseSensitive(asset, "URL");
                        if (cJSON_IsString(url)) {
                            m3u8 = url->valuestring;
                            break;
                        }
                    }
                }
            }
        }
    }
    cJSON_Delete(root);
    return m3u8;
}

/* ---- License ---- */
bool AppleApi::getLicense(const std::string& adamId,
                           const std::string& challenge,
                           const std::string& uri,
                           const std::string& devToken,
                           const std::string& musicToken,
                           const std::string& drmType,
                           std::string& outLicense,
                           int& outRenew) {
    CurlEasy curl;
    if (!curl.ok) return false;

    cJSON* req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "challenge", challenge.c_str());
    cJSON_AddStringToObject(req, "uri", uri.c_str());
    /* Only two DRM systems are supported: wv (default) and pr. */
    const char* keySystem = (drmType == "pr") ? "com.microsoft.playready" : "com.widevine.alpha";
    cJSON_AddStringToObject(req, "key-system", keySystem);
    cJSON_AddStringToObject(req, "adamId", adamId.c_str());
    cJSON_AddBoolToObject(req, "isLibrary", 0);
    cJSON_AddBoolToObject(req, "user-initiated", 1);
    char* printed = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    std::string postBody = printed ? printed : "";
    if (printed) cJSON_free(printed);

    std::string resp;
    curl.setOptStr(CURLOPT_URL, "https://play.itunes.apple.com/WebObjects/MZPlay.woa/wa/acquireWebPlaybackLicense");
    curl.setOptPtr(CURLOPT_WRITEFUNCTION, (void*)&writeCallback);
    curl.setOptPtr(CURLOPT_WRITEDATA, &resp);
    curl.setOptLong(CURLOPT_TIMEOUT_MS, 15000L);
    curl.setOptStr(CURLOPT_POSTFIELDS, postBody.c_str());
    curl.setOptLong(CURLOPT_POST, 1L);
    curl.setOptLong(CURLOPT_POSTFIELDSIZE, (long)postBody.size());

    CurlSlist headers;
    headers.append(strfmt("Authorization: Bearer %s", devToken.c_str()).c_str());
    headers.append(strfmt("X-Apple-Music-User-Token: %s", musicToken.c_str()).c_str());
    headers.append("Content-Type: application/json");
    curl.setOptPtr(CURLOPT_HTTPHEADER, headers.list);

    if (!performRequest(curl)) { LOG_WARN("license curl perform failed"); return false; }
    long lcode = curl.getResponseCode();
    // A zero status means curl_easy_getinfo could not report the status.
    if (lcode != 200 && lcode != 0) {
        LOG_WARN("license http status=%ld", lcode);
        return false;
    }

    cJSON* root = cJSON_Parse(resp.c_str());
    if (!root) { LOG_WARN("license bad json"); return false; }

    bool ok = false;
    cJSON* errors = cJSON_GetObjectItemCaseSensitive(root, "errors");
    cJSON* license = cJSON_GetObjectItemCaseSensitive(root, "license");
    cJSON* renewAfter = cJSON_GetObjectItemCaseSensitive(root, "renew-after");
    if ((!errors || cJSON_GetArraySize(errors) == 0) && cJSON_IsString(license)) {
        outLicense = license->valuestring;
        outRenew = renewAfter ? (int)cJSON_GetNumberValue(renewAfter) : 0;
        ok = true;
    } else {
        LOG_WARN("license response without license field");
    }
    cJSON_Delete(root);
    return ok;
}

/* ---- strfmt ---- */
std::string strfmt(const char* fmt, ...) {
    char buf[4096];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    return std::string(buf);
}
