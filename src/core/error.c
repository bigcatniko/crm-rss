#include "core/error.h"

const char *crm_error_str(CrmError err)
{
    switch (err) {
        case CRM_OK:                 return "OK";
        case CRM_ERR_INVALID_ARG:    return "INVALID_ARG";
        case CRM_ERR_NOT_FOUND:      return "NOT_FOUND";
        case CRM_ERR_ALREADY_EXISTS: return "ALREADY_EXISTS";
        case CRM_ERR_DB_FAILED:      return "DB_FAILED";
        case CRM_ERR_ALLOC_FAILED:   return "ALLOC_FAILED";
        case CRM_ERR_IO_FAILED:      return "IO_FAILED";
        case CRM_ERR_PARSE_FAILED:   return "PARSE_FAILED";
        case CRM_ERR_NETWORK:        return "NETWORK";
        case CRM_ERR_TIMEOUT:        return "TIMEOUT";
        case CRM_ERR_OVERFLOW:       return "OVERFLOW";
        case CRM_ERR_BUFFER_TOO_SMALL: return "BUFFER_TOO_SMALL";
        case CRM_ERR_INTERNAL:       return "INTERNAL";
        case CRM_ERR_SHUTDOWN:       return "SHUTDOWN";
        case CRM_ERR_POOL_EXHAUSTED: return "POOL_EXHAUSTED";
        case CRM_ERR_CRYPTO:         return "CRYPTO";
        case CRM_ERR_AUTH_FAILED:    return "AUTH_FAILED";
        default:                     return "UNKNOWN";
    }
}
