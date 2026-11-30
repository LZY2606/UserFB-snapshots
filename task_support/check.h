#ifndef TASK_CONTENT_CHECK_H
#define TASK_CONTENT_CHECK_H
#ifdef __cplusplus
extern "C" {
#endif
void task_content_check(int ok, const char *file, int line);
#ifdef __cplusplus
}
#endif
#define TASK_CHECK(condition) task_content_check(!!(condition), __FILE__, __LINE__)
#endif
