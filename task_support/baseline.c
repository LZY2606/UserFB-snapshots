#include "libinjection.h"
#include "libinjection_sqli.h"
#include <stdio.h>
#include <string.h>
#define REQUIRE(x) do { if (!(x)) {fprintf(stderr,"baseline failure %d: %s\n",__LINE__,#x);return 1;} } while (0)
static int scan(const char *s,size_t n,int flags,int *comments) {
 struct libinjection_sqli_state st; int count=0; libinjection_sqli_init(&st,s,n,flags);
 while(libinjection_sqli_tokenize(&st)) { ++count;if(st.current->type=='c')++*comments; }
 return count;
}
int main(void) {
 const char sql[]="SELECT 'ab''cd' /* ok */ 7";
 const size_t pos[]={0,8,16,25},len[]={6,6,8,1};
 struct libinjection_sqli_state st; size_t i=0; char fp[8]; int comments=0;
 libinjection_sqli_init(&st,sql,sizeof(sql)-1,FLAG_QUOTE_NONE|FLAG_SQL_ANSI);
 while(libinjection_sqli_tokenize(&st)) { REQUIRE(i<4);REQUIRE(st.current->pos==pos[i] && st.current->len==len[i]);
  if(i==1)REQUIRE(st.current->type=='s' && st.current->str_open=='\'' && st.current->str_close=='\'');
  printf("TOKEN %zu type=%c pos=%zu len=%zu\n",i,st.current->type,st.current->pos,st.current->len);++i;
 }
 REQUIRE(i==4);
 REQUIRE(libinjection_sqli("hello world",11,fp)==0 && fp[0]==0);
 REQUIRE(libinjection_sqli("1 OR 1=1",8,fp)==1 && strcmp(fp,"1&1")==0);
 REQUIRE(scan("1#x\n2",5,FLAG_QUOTE_NONE|FLAG_SQL_MYSQL,&comments)==3 && comments==1);
 comments=0; REQUIRE(scan("1#x\n2",5,FLAG_QUOTE_NONE|FLAG_SQL_ANSI,&comments)==4 && comments==0);
 { const char bytes[]={'a',0,'b','\'',0,'c','\''};
   libinjection_sqli_init(&st,bytes+3,4,FLAG_QUOTE_NONE|FLAG_SQL_ANSI);
   REQUIRE(libinjection_sqli_tokenize(&st)==1 && st.current->pos==1 && st.current->len==2 && st.current->str_close=='\'');
 }
 puts("SQLI_BASELINE_OK tokens=4 literal_pos=8 literal_len=6 mysql_tokens=3 ansi_tokens=4 fingerprint=1&1 nul_slice=ok");
 return 0;
}
