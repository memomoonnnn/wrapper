#include "internal.h"
#include "dobby.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <mutex>
#include <dlfcn.h>
#include <link.h>
#include <new>

extern const char* const fairplayCert;

/* The library hands back owning objects whose template destructors are not
 * exported: drop shared_ptr references through the base class entry point,
 * and free strings / vector buffers explicitly. */
static void release_shared(struct shared_ptr* p) {
    if (p->ctrl_blk) _ZNSt6__ndk119__shared_weak_count16__release_sharedEv(p->ctrl_blk);
    p->obj = nullptr;
    p->ctrl_blk = nullptr;
}

static void release_string(union std_string* s) {
    _ZNSt6__ndk112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED2Ev(s);
}

/* vector<shared_ptr<T>> returned by value: drop each element and free the
 * buffer the library allocated with the libc++ allocator. */
static void release_shared_vector(struct std_vector* v) {
    if (!v->begin) return;
    const size_t n = ((uint8_t*)v->end - (uint8_t*)v->begin) / sizeof(struct shared_ptr);
    struct shared_ptr* p = (struct shared_ptr*)v->begin;
    for (size_t i = 0; i < n; ++i) release_shared(&p[i]);
    ::operator delete(v->begin);
    v->begin = nullptr;
    v->end = nullptr;
    v->end_capacity = nullptr;
}

const char* get_m3u8_download(unsigned long adam, std::vector<AssetSinfGroup>* out_sinfs) {
    struct std_vector items;
    struct std_vector assets;
    union std_string url_str;
    memset(&items, 0, sizeof(items));
    memset(&assets, 0, sizeof(assets));
    memset(&url_str, 0, sizeof(url_str));

    void* purchase_request = malloc(1024);
    memset(purchase_request, 0, 1024);
    _ZN17storeservicescore15PurchaseRequestC2ERKNSt6__ndk110shared_ptrINS_14RequestContextEEE(purchase_request, &g_reqCtx);
    _ZN17storeservicescore15PurchaseRequest23setProcessDialogActionsEb(purchase_request, 1);
    union std_string urlBagKey = new_std_string("subDownload");
    _ZN17storeservicescore15PurchaseRequest12setURLBagKeyERKNSt6__ndk112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEE(purchase_request, &urlBagKey);
    char buyParams[128];
    snprintf(buyParams, sizeof(buyParams), "salableAdamId=%lu&price=0&pricingParameters=SUBS&productType=S", adam);
    union std_string bp = new_std_string(buyParams);
    _ZN17storeservicescore15PurchaseRequest16setBuyParametersERKNSt6__ndk112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEE(purchase_request, &bp);
    _ZN17storeservicescore15PurchaseRequest3runEv(purchase_request);

    char* result = nullptr;
    struct shared_ptr* response = _ZNK17storeservicescore15PurchaseRequest8responseEv(purchase_request);
    if (response && response->obj) {
        struct shared_ptr* error = _ZN17storeservicescore16PurchaseResponse5errorEv(response->obj);
        if (!error || !error->obj) {
            items = _ZNK17storeservicescore16PurchaseResponse5itemsEv(response->obj);
            if (items.begin && items.begin != items.end) {
                struct shared_ptr* firstItem = (struct shared_ptr*)items.begin;
                assets = _ZNK17storeservicescore12PurchaseItem6assetsEv(firstItem->obj);
                if (assets.begin && assets.begin != assets.end) {
                    const size_t asset_count =
                        ((uint8_t*)assets.end - (uint8_t*)assets.begin) / sizeof(struct shared_ptr);
                    struct shared_ptr* lastAsset =
                        (struct shared_ptr*)((uint8_t*)assets.end - sizeof(struct shared_ptr));
                    _ZNK17storeservicescore13PurchaseAsset3URLEv(&url_str, lastAsset->obj);
                    const char* url = std_string_data(&url_str);
                    if (url) result = strdup(url);

                    if (out_sinfs) {
                        for (size_t ai = 0; ai < asset_count; ++ai) {
                            struct shared_ptr* asset = (struct shared_ptr*)assets.begin + ai;
                            if (!asset->obj) continue;
                            AssetSinfGroup group;
                            union std_string asset_url;
                            memset(&asset_url, 0, sizeof(asset_url));
                            _ZNK17storeservicescore13PurchaseAsset3URLEv(&asset_url, asset->obj);
                            const char* asset_url_str = std_string_data(&asset_url);
                            if (asset_url_str) group.url = asset_url_str;
                            release_string(&asset_url);

                            // HLS playlists carry no sinfs; the engine dereferences a missing
                            // "sinfs" key and crashes, so never ask them for one.
                            if (group.url.empty() ||
                                group.url.find(".m3u8") != std::string::npos) {
                                continue;
                            }

                            struct std_vector sinfs;
                            memset(&sinfs, 0, sizeof(sinfs));
                            sinfs = _ZNK17storeservicescore13PurchaseAsset5sinfsEv(asset->obj);
                            const size_t sinf_count = sinfs.begin
                                ? ((uint8_t*)sinfs.end - (uint8_t*)sinfs.begin) / sizeof(struct shared_ptr)
                                : 0;
                            for (size_t si = 0; si < sinf_count; ++si) {
                                struct shared_ptr* sinf = (struct shared_ptr*)sinfs.begin + si;
                                if (!sinf->obj) continue;
                                struct shared_ptr* sinf2 =
                                    _ZNK17storeservicescore12FairPlaySinf9sinf2DataEv(sinf->obj);
                                if (!sinf2 || !sinf2->obj) continue;
                                const size_t len = *(size_t*)((uint8_t*)sinf2->obj + 0x8);
                                const uint8_t* bytes =
                                    *(const uint8_t**)((uint8_t*)sinf2->obj + 0x18);
                                if (!bytes || len == 0) continue;
                                SinfEntry entry;
                                entry.id =
                                    _ZNK17storeservicescore12FairPlaySinf10identifierEv(sinf->obj);
                                entry.sinf2.assign(bytes, bytes + len);
                                group.sinfs.push_back(entry);
                            }
                            release_shared_vector(&sinfs);
                            if (!group.sinfs.empty()) out_sinfs->push_back(group);
                        }
                    }
                }
            }
        }
    }

    release_string(&url_str);
    release_shared_vector(&assets);
    release_shared_vector(&items);
    _ZN17storeservicescore15PurchaseRequestD2Ev(purchase_request);
    free(purchase_request);
    return result;
}

const char* get_m3u8_play(unsigned long adam) {
    union std_string HLS = new_std_string("HLS");
    struct std_vector HLSParam;
    memset(&HLSParam, 0, sizeof(HLSParam));
    HLSParam.begin = (struct shared_ptr*)malloc(sizeof(union std_string));
    memcpy(HLSParam.begin, &HLS, sizeof(union std_string));
    HLSParam.end = (struct shared_ptr*)((uint8_t*)HLSParam.begin + 1);
    HLSParam.end_capacity = HLSParam.end;

    static uint8_t z0 = 0;
    struct shared_ptr ptr_result;
    memset(&ptr_result, 0, sizeof(ptr_result));
    _ZN22SVPlaybackLeaseManager12requestAssetERKmRKNSt6__ndk16vectorINS2_12basic_stringIcNS2_11char_traitsIcEENS2_9allocatorIcEEEENS7_IS9_EEEERKb(
        &ptr_result, leaseMgr, &adam, &HLSParam, &z0);
    free(HLSParam.begin);

    union std_string m3u8;
    memset(&m3u8, 0, sizeof(m3u8));
    char* result = nullptr;
    if (ptr_result.obj && _ZNK23SVPlaybackAssetResponse13hasValidAssetEv(ptr_result.obj)) {
        struct shared_ptr* playbackAsset = _ZNK23SVPlaybackAssetResponse13playbackAssetEv(ptr_result.obj);
        if (playbackAsset && playbackAsset->obj) {
            _ZNK17storeservicescore13PlaybackAsset9URLStringEv(&m3u8, (uint8_t*)playbackAsset->obj);
            const char* m3u8_str = std_string_data(&m3u8);
            if (m3u8_str) result = strdup(m3u8_str);
        }
    }
    release_string(&m3u8);
    release_shared(&ptr_result);
    return result;
}

/* getPersistentKey() returns an owning shared_ptr, and nothing in the library
   drops that reference for us: every key fetched and kept leaks a few KB. */
static void release_persistent_key(struct shared_ptr* key) {
    if (key->ctrl_blk) _ZNSt6__ndk119__shared_weak_count16__release_sharedEv(key->ctrl_blk);
    key->obj = nullptr; key->ctrl_blk = nullptr;
}

/* Releases the key when the scope ends, including when the library throws
   (an Invalid CKC from Apple reaches the HTTP handler as an exception). */
struct persistent_key {
    struct shared_ptr p = {.obj = nullptr, .ctrl_blk = nullptr};
    persistent_key() = default;
    persistent_key(const persistent_key&) = delete;
    persistent_key& operator=(const persistent_key&) = delete;
    ~persistent_key() { release_persistent_key(&p); }
};

/* Fetches the persistent key, one license round trip to Apple, and hands it to
   the caller in persistK so the template capture can reuse it. */
static char* get_content_key_impl(const std::string& adamId, const std::string& keyUri,
                                  struct shared_ptr* persistK) {
    union std_string defaultId = new_std_string(adamId.c_str());
    union std_string keyUriStr = new_std_string(keyUri.c_str());
    union std_string keyFormat = new_std_string("com.apple.streamingkeydelivery");
    union std_string keyFormatVer = new_std_string("1");
    union std_string serverUri = new_std_string("https://play.itunes.apple.com/WebObjects/MZPlay.woa/music/fps");
    union std_string protocolType = new_std_string("simplified");
    union std_string fpsCertStr = new_std_string(fairplayCert);

    release_persistent_key(persistK);
    _ZN21SVFootHillSessionCtrl16getPersistentKeyERKNSt6__ndk112basic_stringIcNS0_11char_traitsIcEENS0_9allocatorIcEEEES8_S8_S8_S8_S8_S8_S8_(
        persistK, FHinstance, &defaultId, &defaultId, &keyUriStr, &keyFormat,
        &keyFormatVer, &serverUri, &protocolType, &fpsCertStr);

    if (!persistK->obj) return nullptr;
    union std_string* pkey = (union std_string*)persistK->obj;
    const char* data = std_string_data(pkey);
    if (!data || !*data) return nullptr;
    return strdup(data);
}

static volatile int g_cap_armed = 0;
static volatile int g_cap_done = 0;
static int g_r1_hooked = 0;
static uint8_t g_cap_ctx[0x8000];
static uint8_t g_cap_state[0x2100];
static uint64_t g_cap_rcx, g_cap_rax, g_cap_rdx, g_cap_r9, g_cap_rbp;

extern "C" void r1_capture_cb(RegisterContext* ctx, const HookEntryInfo* info) {
    (void)info;
    if (!g_cap_armed || g_cap_done) return;
    if ((ctx->general.regs.rsi & 0xff) != 8) return;
    uint64_t r9 = ctx->general.regs.r9;
    uint64_t rbp = ctx->general.regs.rbp;
    memcpy(g_cap_ctx, (void*)(uintptr_t)r9, 0x8000);
    memcpy(g_cap_state, (void*)(uintptr_t)(rbp - 0x2000), 0x2100);
    g_cap_rcx = ctx->general.regs.rcx;
    g_cap_rax = ctx->general.regs.rax;
    g_cap_rdx = ctx->general.regs.rdx;
    g_cap_r9 = r9;
    g_cap_rbp = rbp;
    g_cap_done = 1;
}

static int _find_lib_cb(struct dl_phdr_info* info, size_t size, void* data) {
    (void)size;
    if (info->dlpi_name && strstr(info->dlpi_name, "libCoreLSKD.so")) {
        *(uintptr_t*)data = info->dlpi_addr;
        return 1;
    }
    return 0;
}
static uintptr_t get_lib_core_lskd_base(void) {
    uintptr_t base = 0;
    dl_iterate_phdr(_find_lib_cb, &base);
    return base;
}
static void setup_r1_hook(void) {
    if (g_r1_hooked) return;
    uintptr_t base = get_lib_core_lskd_base();
    if (!base) { LOG_WARN("libCoreLSKD not loaded"); return; }
    void* r1 = (void*)(base + 0x1d5709);
    if (DobbyInstrument(r1, r1_capture_cb) == 0) {
        g_r1_hooked = 1;
        LOG_DEBUG("R1 hook installed @ %p (base 0x%lx)", r1, base);
    } else {
        LOG_WARN("R1 hook install failed @ %p", r1);
    }
}

/* ---- CKC -> contentKey conversion capture ----
 * getPersistentKey() hands the CKC from /fps to the KD engine's
 * KDPersistFromCKCWithAT (the exported MYiCHr2n1RFBPK6tHo in
 * libandroidappmusic.so) and gets back the playable contentKey: 468 bytes online,
 * 452 bytes offline.  That result never reaches SVFootHillPKey, which keeps
 * the original CKC, so /key cannot see it.  Hook the entry once, copy the
 * input CKC, the AT and the converted blob, so /key can report the short
 * contentKey instead of the long CKC.
 * The output buffer is owned by the KD engine and must not be freed; it is
 * only ever copied here. */
typedef int (*kd_persist_fn)(void* kd_exchange, const void* ckc, uint32_t ckc_len,
                             const void* at, uint32_t at_len,
                             uint8_t** out_buf, uint32_t* out_len);

static kd_persist_fn g_kd_persist_orig = nullptr;
static int g_kd_hooked = 0;
static std::mutex g_kd_cap_mutex;
static uint64_t g_kd_seq = 0;
static void* g_kd_exchange = nullptr;
static std::string g_kd_ckc;
static std::string g_kd_at;
static std::string g_kd_out;
static int g_kd_rc = 0;


static int kd_persist_hook(void* kd_exchange, const void* ckc, uint32_t ckc_len,
                           const void* at, uint32_t at_len,
                           uint8_t** out_buf, uint32_t* out_len) {
    int rc = -1;
    if (g_kd_persist_orig)
        rc = g_kd_persist_orig(kd_exchange, ckc, ckc_len, at, at_len, out_buf, out_len);
    std::lock_guard<std::mutex> lock(g_kd_cap_mutex);
    g_kd_rc = rc;
    g_kd_exchange = kd_exchange;
    if (ckc && ckc_len) g_kd_ckc.assign((const char*)ckc, ckc_len);
    else g_kd_ckc.clear();
    if (at && at_len) g_kd_at.assign((const char*)at, at_len);
    else g_kd_at.clear();
    if (rc == 0 && out_buf && *out_buf && out_len && *out_len)
        g_kd_out.assign((const char*)*out_buf, *out_len);
    else
        g_kd_out.clear();
    ++g_kd_seq;
    return rc;
}

static void setup_kd_persist_hook(void) {
    if (g_kd_hooked) return;
    void* fn = dlsym(RTLD_DEFAULT, "MYiCHr2n1RFBPK6tHo");
    if (!fn) {
        /* the library is a DT_NEEDED dependency, but fall back to its own
           handle in case it was loaded into a private scope */
        void* lib = dlopen("libandroidappmusic.so", RTLD_NOW | RTLD_NOLOAD);
        if (lib) fn = dlsym(lib, "MYiCHr2n1RFBPK6tHo");
    }
    if (!fn) { LOG_WARN("KDPersistFromCKCWithAT not found"); return; }
    if (DobbyHook(fn, (void*)kd_persist_hook, (void**)&g_kd_persist_orig) == 0) {
        g_kd_hooked = 1;
        LOG_DEBUG("KD persist hook installed @ %p", fn);
    } else {
        LOG_WARN("KD persist hook install failed @ %p", fn);
    }
}

uint64_t kd_capture_seq(void) {
    std::lock_guard<std::mutex> lock(g_kd_cap_mutex);
    return g_kd_seq;
}

/* Copies the conversion produced after after_seq; false when the library
   converted nothing since then (an offline key, for instance). */
bool take_kd_capture(uint64_t after_seq, std::string* out, std::string* ckc, int* rc) {
    std::lock_guard<std::mutex> lock(g_kd_cap_mutex);
    if (g_kd_seq == after_seq) return false;
    if (out) *out = g_kd_out;
    if (ckc) *ckc = g_kd_ckc;
    if (rc) *rc = g_kd_rc;
    return true;
}

static void* preshareCtx = nullptr;
static struct shared_ptr preshareOwner = {.obj = nullptr, .ctrl_blk = nullptr};
static struct shared_ptr preshareKey = {.obj = nullptr, .ctrl_blk = nullptr};
/* known, when set, is the persistent key get_content_key_impl already fetched
   for this adam and uri; without it the key is fetched again into fetched,
   which the caller releases after the context made from it. */
static void* getKdContext(const std::string& adam, const std::string& uri, struct shared_ptr* owner,
                          const struct shared_ptr* known, struct shared_ptr* fetched) {
    uint8_t isPreshare = (adam == "0");
    if (isPreshare && preshareCtx) return preshareCtx;

    union std_string defaultId = new_std_string(adam.c_str());
    union std_string keyUri = new_std_string(uri.c_str());
    union std_string keyFormat = new_std_string("com.apple.streamingkeydelivery");
    union std_string keyFormatVer = new_std_string("1");
    union std_string serverUri = new_std_string("https://play.itunes.apple.com/WebObjects/MZPlay.woa/music/fps");
    union std_string protocolType = new_std_string("simplified");
    union std_string fpsCert = new_std_string(fairplayCert);

    const struct shared_ptr* persistK = known;
    if (!persistK || !persistK->obj) {
        release_persistent_key(fetched);
        _ZN21SVFootHillSessionCtrl16getPersistentKeyERKNSt6__ndk112basic_stringIcNS0_11char_traitsIcEENS0_9allocatorIcEEEES8_S8_S8_S8_S8_S8_S8_(
            fetched, FHinstance, &defaultId, &defaultId, &keyUri, &keyFormat,
            &keyFormatVer, &serverUri, &protocolType, &fpsCert);
        persistK = fetched;
    }
    if (!persistK->obj) return nullptr;

    struct shared_ptr SVFootHillPContext = {.obj = nullptr, .ctrl_blk = nullptr};
    _ZN21SVFootHillSessionCtrl14decryptContextERKNSt6__ndk112basic_stringIcNS0_11char_traitsIcEENS0_9allocatorIcEEEERKN11SVDecryptor15SVDecryptorTypeERKb(
        &SVFootHillPContext, FHinstance, (union std_string*)persistK->obj);
    if (!SVFootHillPContext.obj) return nullptr;

    void* kdContext = *_ZNK18SVFootHillPContext9kdContextEv(SVFootHillPContext.obj);
    if (kdContext && isPreshare) {
        preshareCtx = kdContext;
        preshareOwner = SVFootHillPContext;
    } else {
        *owner = SVFootHillPContext;
    }
    return kdContext;
}

/* Every decryptContext() result is held twice: by the shared_ptr it returns
   and by the session controller's persistent-key context map, which only
   resetAllContexts() empties. Keeping either alive leaks the FairPlay context,
   and after 1024 of them every /key fails with KDCanProcessCKC -42786. A
   captured template is a copy, so drop both once it has been taken. */
static void release_decrypt_ctxs(struct shared_ptr* owner) {
    if (owner->obj) _ZNSt6__ndk110shared_ptrI18SVFootHillPContextED2Ev(owner);
    owner->obj = nullptr; owner->ctrl_blk = nullptr;
    if (preshareOwner.obj) _ZNSt6__ndk110shared_ptrI18SVFootHillPContextED2Ev(&preshareOwner);
    preshareOwner.obj = nullptr; preshareOwner.ctrl_blk = nullptr;
    preshareCtx = nullptr;
    _ZN21SVFootHillSessionCtrl16resetAllContextsEv(FHinstance);
    release_persistent_key(&preshareKey);
}

static void refresh_decrypt_ctx() {
    uint8_t autom = 1;
    _ZN22SVPlaybackLeaseManager12requestLeaseERKb(leaseMgr, &autom);
    struct shared_ptr none = {.obj = nullptr, .ctrl_blk = nullptr};
    release_decrypt_ctxs(&none);
    preshareCtx = getKdContext("0", "skd://itunes.apple.com/P000000000/s1/e1", &none, nullptr, &preshareKey);
    LOG_WARN("refreshed context");
}

static int capture_content_template(const std::string& adam, const std::string& uri,
                                     uint8_t* cap_ctx, uint8_t* cap_state,
                                     uint64_t* rcx, uint64_t* rax, uint64_t* rdx,
                                     uint64_t* r9, uint64_t* rbp,
                                     const struct shared_ptr* known, int with_refresh) {
    if (with_refresh) refresh_decrypt_ctx();
    persistent_key fetched;
    struct shared_ptr owner = {.obj = nullptr, .ctrl_blk = nullptr};
    void* kdPtr = (void*)getKdContext(adam, uri, &owner, known, &fetched.p);
    if (!kdPtr || !*(void**)kdPtr) { LOG_WARN("getKdContext failed"); release_decrypt_ctxs(&owner); return -1; }
    void* kd = *(void**)kdPtr;
    setup_r1_hook();
    if (!g_r1_hooked) { release_decrypt_ctxs(&owner); return -1; }
    g_cap_armed = 1;
    g_cap_done = 0;
    uint8_t dummy[64] = {0};
    NfcRKVnxuKZy04KWbdFu71Ou(kd, 5, dummy, dummy, 64);
    g_cap_armed = 0;
    release_decrypt_ctxs(&owner);
    if (!g_cap_done) { LOG_WARN("R1 capture triggered but no data"); return -1; }
    memcpy(cap_ctx, g_cap_ctx, 0x8000);
    memcpy(cap_state, g_cap_state, 0x2100);
    *rcx = g_cap_rcx; *rax = g_cap_rax; *rdx = g_cap_rdx;
    *r9 = g_cap_r9; *rbp = g_cap_rbp;
    return 0;
}

std::string get_m3u8(const std::string& adamId) {
    unsigned long adamID = strtoul(adamId.c_str(), nullptr, 10);
    if (adamID == 0) return "";
    std::lock_guard<std::mutex> lock(g_playback_mutex);
    const char* m3u8 = nullptr;
    if (offlineFlag) {
        m3u8 = get_m3u8_download(adamID, nullptr);
        if (!m3u8) m3u8 = get_m3u8_play(adamID);
    } else {
        m3u8 = get_m3u8_play(adamID);
        if (!m3u8) m3u8 = get_m3u8_download(adamID, nullptr);
    }
    if (!m3u8) return "";
    std::string result(m3u8);
    free((void*)m3u8);
    return result;
}
std::string get_m3u8_with_sinfs(const std::string& adamId, std::vector<AssetSinfGroup>* out_sinfs) {
    unsigned long adamID = strtoul(adamId.c_str(), nullptr, 10);
    if (adamID == 0) return "";
    std::lock_guard<std::mutex> lock(g_playback_mutex);
    /* The sinf2 blobs are re-wrapped on every purchase, so the download
       request has to run; fall back to the lease path only if it fails. */
    const char* m3u8 = get_m3u8_download(adamID, out_sinfs);
    if (!m3u8) m3u8 = get_m3u8_play(adamID);
    if (!m3u8) return "";
    std::string result(m3u8);
    free((void*)m3u8);
    return result;
}


std::string get_key(const std::string& adamId, const std::string& uri,
                    uint8_t* ctx, uint8_t* state,
                    uint64_t* rcx, uint64_t* rax, uint64_t* rdx,
                    uint64_t* r9, uint64_t* rbp,
                    std::string* content_key_bin) {
    std::lock_guard<std::mutex> lock(g_playback_mutex);
    setup_kd_persist_hook();
    const uint64_t kd_seq = kd_capture_seq();
    persistent_key persistK;
    char* ck = get_content_key_impl(adamId, uri, &persistK.p);
    if (!ck) return "";
    std::string result(ck);
    free(ck);
    /* the KD engine already converted this CKC while fetching it; that
       binary blob is what a CDM consumes, the string above stays the CKC */
    if (content_key_bin) {
        std::string bin;
        int kd_rc = 0;
        if (take_kd_capture(kd_seq, &bin, nullptr, &kd_rc)) *content_key_bin = bin;
    }
    if (ctx && state) {
        /* Reusing the persistent key saves a second license round trip, about
           half of each /key. The retry after a refresh fetches a fresh one. */
        if (capture_content_template(adamId, uri, ctx, state, rcx, rax, rdx, r9, rbp, &persistK.p, 0) != 0) {
            LOG_INFO("capture without refresh failed, retry with refresh");
            if (capture_content_template(adamId, uri, ctx, state, rcx, rax, rdx, r9, rbp, nullptr, 1) != 0) {
                LOG_WARN("content template capture failed");
            }
        }
    }
    return result;
}
