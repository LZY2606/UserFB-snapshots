新增 fonsSetUploadCallback(FONScontext*, int (*)(void*,int*,const unsigned char*))，回调用原 params.userPtr，返回1表示已接收。FONSdrawProgress 含 const char* next、float x、int blocked。fonsDrawTextAsync 参数与 fonsDrawText 相同，返回此进度；fonsRetryUpload(FONScontext*) 返回1表示无待提交，0表示仍阻塞。
满批拒绝后，context 持有一份活动续作状态，包括原输入范围、对齐原点、上一 glyph 和逻辑 pen。调用者保持原字符串生存，上传重试成功后调用 fonsContinueTextAsync(FONScontext*)，它返回同样的 FONSdrawProgress，继续这份上下文；不得重新按剩余子串排版。输入到末尾且最后批提交成功时释放活动状态，期间新 begin 返回忙，不替换它。
异步模式的上传确认由 checked 回调决定，fonsValidateTexture 的查询不能清掉待确认区域。存在阻塞批时 fonsDrawDebug 不得触发未确认纹理的绘制或清空该批。
