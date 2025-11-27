
#include "auth/middleware.h"
#include "http/response.h"
#include "util/log.h"
#include <string.h>

bool auth_is_authenticated(const HttpRequest *req, SessionStore *store)
{
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(store != NULL);


    if (req->session_id[0] == '\0') {
        return false;
    }


    int64_t user_id = 0;
    CrmError err = session_get_user_id(store, req->session_id, &user_id);


    if (err != CRM_OK || user_id == 0) {
        return false;
    }

    return true;
}

CrmError auth_get_user_id(const HttpRequest *req, SessionStore *store, int64_t *out_user_id)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(store);
    CRM_CHECK_NULL(out_user_id);


    *out_user_id = 0;


    if (req->session_id[0] == '\0') {
        return CRM_OK;
    }


    CrmError err = session_get_user_id(store, req->session_id, out_user_id);
    if (err == CRM_ERR_NOT_FOUND) {

        *out_user_id = 0;
        return CRM_OK;
    }

    return err;
}

bool auth_require(const HttpRequest *req, HttpResponse *resp, SessionStore *store)
{
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(store != NULL);


    if (auth_is_authenticated(req, store)) {
        return true;
    }



    char redirect_url[256];


    if (req->path && req->path[0] != '\0') {

        snprintf(redirect_url, sizeof(redirect_url), "/login?return=%s", req->path);
    } else {

        snprintf(redirect_url, sizeof(redirect_url), "/login");
    }

    log_info("Auth required: redirecting to %s", redirect_url);


    if (req->is_htmx) {
        (void)http_response_add_header(resp, "HX-Redirect", redirect_url);
        (void)http_response_set_status(resp, HTTP_200_OK);
    } else {
        (void)http_response_redirect(resp, redirect_url);
    }

    return false;
}
