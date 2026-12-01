#ifndef CONTEXT_FIXTURE_H
#define CONTEXT_FIXTURE_H
#include "ass.h"
#include <stdlib.h>
#include <string.h>
static int fixture_font(ASS_Library*l,const char*p){FILE*f=fopen(p,"rb");if(!f)return 0;if(fseek(f,0,SEEK_END))return 0;long n=ftell(f);rewind(f);char*b=malloc(n);if(!b){fclose(f);return 0;}int ok=fread(b,1,n,f)==(size_t)n;fclose(f);if(ok)ass_add_font(l,p,b,n);free(b);return ok;}
static ASS_Renderer* fixture_renderer(ASS_Library*l){if(!fixture_font(l,"task_support/fonts/NotoSans-Regular.ttf")||!fixture_font(l,"task_support/fonts/NotoSansArabic-Regular.ttf")||!fixture_font(l,"task_support/fonts/NotoSansHebrew-Regular.ttf"))return NULL;ASS_Renderer*r=ass_renderer_init(l);if(!r)return NULL;ass_set_frame_size(r,320,180);ass_set_storage_size(r,320,180);ass_set_fonts(r,NULL,"Noto Sans",ASS_FONTPROVIDER_NONE,NULL,1);return r;}
static ASS_Track* fixture_track(ASS_Library*l){return ass_read_file(l,"task_support/context_fixture.ass",NULL);}
#endif
