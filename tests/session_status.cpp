#include "session_status.h"
#include <cassert>
#include <cstring>

int main() {
    const char* rejected = R"({"errors":[{"detail":"Music User Token has expired."}]})";
    assert(!strcmp(storefront_auth_state(200, R"({"data":[{"id":"jp"}]})"), "authenticated"));
    assert(!strcmp(storefront_auth_state(403, rejected), "login_required"));
    assert(!strcmp(storefront_auth_state(403, R"({"errors":[{"title":"Invalid Media User Token"}]})"), "login_required"));
    assert(!strcmp(storefront_auth_state(403, R"({"errors":[{"title":"Forbidden"}]})"), "unknown"));
    assert(!strcmp(storefront_auth_state(403, R"({"errors":[{"title":"Invalid Developer Token"}]})"), "unknown"));
    assert(!strcmp(storefront_auth_state(401, rejected), "unknown"));
    assert(!strcmp(storefront_auth_state(503, rejected), "unknown"));
    assert(!strcmp(storefront_auth_state(200, R"({"data":[]})"), "unknown"));
    assert(!strcmp(storefront_auth_state(403, "not JSON"), "unknown"));
}
