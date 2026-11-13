/* The test includes the module to exercise restart and failed-write recovery
 * without exposing private catalog state through production APIs. */
#include <assert.h>
#include <sys/stat.h>
#include "../src/claw_im_catalog.c"
static claw_im_catalog_handle_t catalog;
static char catalog_path[256];

static const char *root;
static uint32_t live[16], next_id;
static size_t live_count, submits, history_calls;
static bool fail_submit;

esp_err_t claw_paths_join(claw_path_root_t kind, const char *suffix, char *out, size_t size)
{
    return snprintf(out,size,"%s/%s",root,suffix) < size ? ESP_OK : ESP_ERR_INVALID_SIZE;
}
esp_err_t claw_agent_session_create(claw_agent_session_persistence_t persistence,uint32_t *out)
{
    assert(persistence == CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT);
    *out = ++next_id; live[live_count++] = *out; return ESP_OK;
}
esp_err_t claw_agent_session_list(uint32_t *out,size_t capacity,size_t *count)
{
    *count = live_count;
    if (capacity < live_count) return ESP_ERR_INVALID_SIZE;
    if (live_count) memcpy(out,live,live_count*sizeof(*live));
    return ESP_OK;
}
esp_err_t claw_agent_session_delete(uint32_t id)
{
    for (size_t i=0;i<live_count;i++) if (live[i]==id) {
        memmove(live+i,live+i+1,(live_count-i-1)*sizeof(*live));live_count--;return ESP_OK;
    }
    return ESP_ERR_NOT_FOUND;
}
esp_err_t claw_im_session_forget(uint32_t id) { return ESP_OK; }
esp_err_t claw_agent_session_read_history(uint32_t id,size_t before,size_t limit,char *out,size_t size)
{
    history_calls++;
    if (size < 16384) return ESP_ERR_INVALID_SIZE;
    snprintf(out,size,"{\"messages\":[],\"total\":0,\"run_state\":\"idle\"}");
    return ESP_OK;
}
esp_err_t claw_cap_call(const char *name,const char *input,const claw_cap_call_context_t *ctx,char *out,size_t size)
{
    assert(!strcmp(name,"agent"));
    assert(ctx->session_id && strtoul(ctx->session_id,NULL,10) > 0);
    assert(!strcmp(ctx->correlation_id,"client-id"));
    cJSON *request = cJSON_Parse(input);
    assert(request);
    const char *method = str(request,"method");
    esp_err_t err = ESP_OK;
    if (!strcmp(method,"session.open")) err = ESP_ERR_INVALID_STATE; /* Already attached. */
    else { assert(!strcmp(method,"session.submit")); submits++; if(fail_submit) err=ESP_FAIL; }
    cJSON_Delete(request);
    snprintf(out,size,"{}"); return err;
}

static void restart(void)
{
    claw_im_catalog_delete(catalog);
    assert(claw_im_catalog_create(&(claw_im_catalog_config_t){.path=catalog_path}, &catalog) == ESP_OK);
}

int main(int argc,char **argv)
{
    assert(argc==2); root=argv[1];
    snprintf(catalog_path,sizeof(catalog_path),"%s/agent/ui_sessions.json",root);
    assert(claw_im_catalog_create(&(claw_im_catalog_config_t){.path=catalog_path}, &catalog) == ESP_OK);
    claw_im_session_info_t *first=calloc(1,sizeof(*first)), *second=calloc(1,sizeof(*second));
    assert(first && second);
    assert(claw_im_catalog_create_session(catalog, first)==ESP_OK);
    assert(claw_im_catalog_create_session(catalog, second)==ESP_OK);
    assert(first->session_id != second->session_id && strcmp(first->id,second->id));
    assert(claw_im_catalog_note(catalog, first->session_id,"web","web-ui","你好，世界")==ESP_OK);
    cJSON *page=NULL;
    assert(claw_im_catalog_list(catalog, "web",0,1,&page)==ESP_OK);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(page,"has_more")));
    assert(!strcmp(str(cJSON_GetArrayItem(cJSON_GetObjectItem(page,"items"),0),"session"),first->id));
    cJSON_Delete(page);
    assert(claw_im_catalog_rename(catalog, first->id,"renamed")==ESP_OK);
    restart();
    assert(claw_im_catalog_get(catalog, first->id,first)==ESP_OK && !strcmp(first->title,"renamed"));
    assert(claw_im_catalog_set_delivery(catalog, first->session_id,"failed")==ESP_OK);
    assert(claw_im_catalog_get(catalog, first->id,first)==ESP_OK && !strcmp(first->delivery_state,"failed"));
    assert(claw_im_catalog_submit(catalog, first,"hello","client-id")==ESP_OK && submits==1);
    fail_submit=true;
    assert(claw_im_catalog_submit(catalog, first,"hello","client-id")==ESP_FAIL && submits==2);
    assert(claw_im_catalog_read_history(catalog, first->session_id,0,30,&page)==ESP_OK && history_calls==2);
    cJSON_Delete(page);
    /* A failed durable update must keep failing reads until it is saved. */
    char path[512], moved[512];
    snprintf(path,sizeof(path),"%s/agent",root); snprintf(moved,sizeof(moved),"%s/moved",root);
    assert(rename(path,moved)==0);
    assert(claw_im_catalog_rename(catalog, first->id,"pending")!=ESP_OK);
    assert(claw_im_catalog_get(catalog, first->id,first)!=ESP_OK);
    assert(rename(moved,path)==0);
    assert(claw_im_catalog_get(catalog, first->id,first)==ESP_OK && !strcmp(first->title,"pending"));
    assert(claw_im_catalog_delete_session(catalog, first->id)==ESP_OK);
    assert(claw_im_catalog_get(catalog, first->id,first)==ESP_ERR_NOT_FOUND);
    assert(claw_im_catalog_list(catalog, "qq",0,30,&page)==ESP_OK && cJSON_GetArraySize(cJSON_GetObjectItem(page,"items"))==0);
    cJSON_Delete(page);
    claw_im_catalog_delete(catalog);
    free(first);free(second);
    puts("PASS: IM catalog persistence, pagination, Rust RPC, history growth, deletion and write failures");
    return 0;
}
