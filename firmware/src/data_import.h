/* data_import.h — legacy admin/cloud migration import HTTP endpoints. */
#pragma once
#include "esp_http_server.h"

esp_err_t h_api_session_import(httpd_req_t *req);
esp_err_t h_api_log_import(httpd_req_t *req);
