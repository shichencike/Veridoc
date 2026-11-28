/* docs.h - 命令文档系统 */
#ifndef VD_DOCS_H
#define VD_DOCS_H

typedef struct {
    const char *name;       /* 命令名 */
    const char *summary;    /* 一行摘要 */
    const char *usage;      /* 用法 */
    const char *desc;       /* 详细说明 */
    const char *example;    /* 示例 */
} vd_doc_t;

/* 按名称查找命令文档，返回 NULL 表示未找到 */
const vd_doc_t *vd_doc_find(const char *name);

/* 返回所有命令文档（以 NULL 结束） */
const vd_doc_t *vd_doc_all(void);

/* 打印命令列表（简洁版） */
void vd_doc_list(void);

/* 打印某个命令的完整文档 */
void vd_doc_show(const char *name);

#endif /* VD_DOCS_H */
