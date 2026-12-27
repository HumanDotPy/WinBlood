#include "../zrq_find_svc/c/exclusions.h"
#include <assert.h>

int main(void) {
    SearchExclusions list={0};
    const char rules[]="\xef\xbb\xbf# ignored\r\n D:/Builds/ \r\nW:\nnode_modules\ncache/packs\n";
    parse_exclusions(&list,rules,sizeof(rules)-1);
    assert(list.count==4);
    assert(excluded_path(&list,"d:\\BUILDS\\file"));
    assert(excluded_path(&list,"w:\\"));
    assert(excluded_path(&list,"C:\\path\\NODE_MODULES"));
    assert(excluded_path(&list,"C:/cache/packs/item"));
    assert(!excluded_path(&list,"D:\\Builds2"));
    assert(!excluded_path(&list,"E:\\Builds"));
    assert(!excluded_path(&list,"C:\\node_modules.bak"));
    assert(!excluded_path(&list,"C:\\newcache\\packs"));
    parse_exclusions(&list,"",0);
    assert(!excluded_path(&list,"w:\\file"));
    return 0;
}
