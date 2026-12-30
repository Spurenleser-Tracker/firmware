#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../main/upload_queue.c"
static flash_ring_t ring;
static unsigned char memory[8*RING_SECTOR_SIZE];
static char persisted_server[128],pending_server[128];
static uint64_t persisted_cursor,pending_cursor;
static bool fail_commit;
static bool fail_flash_scan;
static const char *test_backend="flash";
static bool read_bytes(void *ctx,size_t offset,void *data,size_t size){(void)ctx;memcpy(data,memory+offset,size);return true;}
static bool write_bytes(void *ctx,size_t offset,const void *data,size_t size){(void)ctx;memcpy(memory+offset,data,size);return true;}
static bool erase_bytes(void *ctx,size_t offset,size_t size){(void)ctx;memset(memory+offset,255,size);return true;}
bool journal_flash_after(uint64_t after,ring_position_fn fn,void *context){return !fail_flash_scan && flash_ring_visit_after(&ring,after,fn,context);}
const char *journal_backend(void){return test_backend;}
esp_err_t nvs_open(const char *name,int mode,nvs_handle_t *handle){(void)name;(void)mode;*handle=1;strcpy(pending_server,persisted_server);pending_cursor=persisted_cursor;return ESP_OK;}
esp_err_t nvs_get_str(nvs_handle_t h,const char *name,char *out,size_t *size){(void)h;(void)name;if(!persisted_server[0])return -1;assert(*size>strlen(persisted_server));strcpy(out,persisted_server);return ESP_OK;}
esp_err_t nvs_set_str(nvs_handle_t h,const char *name,const char *value){(void)h;(void)name;strcpy(pending_server,value);return ESP_OK;}
esp_err_t nvs_get_u64(nvs_handle_t h,const char *name,uint64_t *out){(void)h;(void)name;*out=persisted_cursor;return ESP_OK;}
esp_err_t nvs_set_u64(nvs_handle_t h,const char *name,uint64_t value){(void)h;(void)name;pending_cursor=value;return ESP_OK;}
esp_err_t nvs_commit(nvs_handle_t h){(void)h;if(fail_commit)return -1;strcpy(persisted_server,pending_server);persisted_cursor=pending_cursor;return ESP_OK;}
void nvs_close(nvs_handle_t h){(void)h;}
static void add(unsigned seq,const char *type,int stay)
{
    char record[300];int n;
    if(stay<0)n=snprintf(record,sizeof(record),"{\"device\":\"000000000001\",\"boot\":\"00000000000000000000000000000002\",\"seq\":%u,\"type\":\"%s\",\"data\":{\"battery_mv\":4000}}\n",seq,type);
    else n=snprintf(record,sizeof(record),"{\"device\":\"000000000001\",\"boot\":\"00000000000000000000000000000002\",\"seq\":%u,\"type\":\"%s\",\"data\":{\"latitude\":52.3,\"stay_fixes\":%d}}\n",seq,type,stay);
    assert(flash_ring_append(&ring,record,n));
}
static unsigned sequence(const upload_batch_t *batch,unsigned index)
{
    const char *row=batch->body;
    while(index--)row+=strlen(row)+1;
    cJSON *event=cJSON_Parse(row);
    unsigned seq=cJSON_GetObjectItemCaseSensitive(event,"seq")->valueint;
    cJSON_Delete(event);
    return seq;
}
static void expect_ids(const upload_batch_t *batch,const unsigned *seqs,unsigned count)
{
    assert(batch->count==count);
    for(unsigned i=0;i<count;i++)assert(sequence(batch,i)==seqs[i]);
}
static void stay_test(ring_io_t io)
{
    memset(memory,255,sizeof(memory));assert(flash_ring_open(&ring,io));
    scope[0]=0;acknowledged=0;persisted_server[0]=0;persisted_cursor=0;
    // A stop with four fixes and battery records between them: first and last only, battery kept.
    add(1,"position",1);add(2,"battery",-1);add(3,"position",2);add(4,"battery",-1);
    add(5,"position",3);add(6,"battery",-1);add(7,"position",4);add(8,"battery",-1);
    upload_batch_t batch;
    assert(upload_queue_read("https://stay.test",&batch));
    {unsigned seqs[]={1,2,4,6,8,7};expect_ids(&batch,seqs,6);}
    assert(upload_queue_ack(&batch));
    // The stop continues into the next upload: first and last of this upload, then movement starts.
    add(9,"position",5);add(10,"position",6);add(11,"position",7);add(12,"position",8);
    add(13,"position",0);add(14,"position",0);add(15,"position",1);add(16,"position",2);
    assert(upload_queue_read("https://stay.test",&batch));
    {unsigned seqs[]={9,12,13,14,15,16};expect_ids(&batch,seqs,6);}
    assert(upload_queue_ack(&batch));
    assert(!upload_queue_read("https://stay.test",&batch));
    // A long stop never splits its held last point from the batch, and nothing is skipped past it.
    for(unsigned i=17;i<60;i++)add(i,i%2?"position":"battery",i%2?(int)(i-15):-1);
    unsigned sent=0;uint64_t last=0;unsigned last_id=0;
    while(upload_queue_read("https://stay.test",&batch)) {
        assert(batch.count<=UPLOAD_BATCH);sent+=batch.count;last=batch.position;
        last_id=sequence(&batch,batch.count-1);assert(upload_queue_ack(&batch));
    }
    assert(last>0 && sent<43 && last_id==59);
    for(unsigned i=60;i<64;i++) {
        char record[256];
        int n=snprintf(record,sizeof(record),"{\"device\":\"000000000001\",\"boot\":\"00000000000000000000000000000002\","
            "\"seq\":%u,\"type\":\"position\",\"data\":{\"stay_fixes\":%u,\"live\":true}}",i,i);
        assert(flash_ring_append(&ring,record,n));
    }
    assert(upload_queue_read("https://stay.test",&batch));
    unsigned live_ids[]={60,61,62,63};expect_ids(&batch,live_ids,4);
}
int main(void){
 memset(memory,255,sizeof(memory));ring_io_t io={NULL,sizeof(memory),read_bytes,write_bytes,erase_bytes};assert(flash_ring_open(&ring,io));
 for(unsigned i=1;i<=40;i++){char record[256];int n=snprintf(record,sizeof(record),"{\"device\":\"000000000001\",\"boot\":\"00000000000000000000000000000001\",\"seq\":%u}\n",i);assert(flash_ring_append(&ring,record,n));}
 upload_batch_t first,next;
 assert(upload_queue_read("https://one.test",&first) && first.count==16);
 upload_queue_stats_t stats;
 assert(upload_queue_stats("https://one.test",100,&stats));
 assert(stats.pending_records==40 && stats.pending_bytes>0 && !stats.truncated && persisted_cursor==0);
 assert(upload_queue_stats("https://one.test",5,&stats));
 assert(stats.pending_records==5 && stats.pending_bytes>0 && stats.truncated && persisted_cursor==0);
 fail_flash_scan=true;assert(!upload_queue_stats("https://one.test",100,&stats));fail_flash_scan=false;
 assert(upload_queue_read("https://one.test",&next) && first.used==next.used && !memcmp(first.body,next.body,first.used));
 fail_commit=true;assert(!upload_queue_ack(&first));assert(upload_queue_read("https://one.test",&next) && first.used==next.used && !memcmp(first.body,next.body,first.used));
 fail_commit=false;assert(upload_queue_ack(&first));
 uint64_t saved_cursor=persisted_cursor;
 assert(upload_queue_stats("https://one.test",100,&stats));
 assert(stats.pending_records==24 && stats.pending_bytes>0 && !stats.truncated && persisted_cursor==saved_cursor);
 assert(upload_queue_read("https://one.test",&next) && next.count==16 && sequence(&next,0)==17);
 scope[0]=0;acknowledged=0;assert(flash_ring_open(&ring,io));
 assert(upload_queue_read("https://one.test",&next) && sequence(&next,0)==17);assert(upload_queue_ack(&next));
 assert(upload_queue_read("https://one.test",&next) && next.count==8 && sequence(&next,0)==33);assert(upload_queue_ack(&next));
 assert(!upload_queue_read("https://one.test",&next));
 assert(upload_queue_read("https://two.test",&next) && first.used==next.used && !memcmp(first.body,next.body,first.used));
 stay_test(io);
 puts("PASS: upload batches, lost acknowledgement, failed cursor commit, reboot resume, server scope");
}
