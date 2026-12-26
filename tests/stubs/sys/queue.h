#ifndef TEST_STUB_SYS_QUEUE_H
#define TEST_STUB_SYS_QUEUE_H

#include <stddef.h>

/*
 * Minimal self-contained BSD LIST API subset used by the host menu-state test.
 */

#define LIST_HEAD(name, type)                                                  \
    struct name {                                                              \
        struct type *lh_first;                                                 \
    }

#define LIST_HEAD_INITIALIZER(head) {NULL}

#define LIST_ENTRY(type)                                                       \
    struct {                                                                   \
        struct type *le_next;                                                  \
        struct type **le_prev;                                                 \
    }

#define LIST_FIRST(head) ((head)->lh_first)
#define LIST_EMPTY(head) (LIST_FIRST((head)) == NULL)
#define LIST_NEXT(elm, field) ((elm)->field.le_next)

#define LIST_INIT(head)                                                        \
    do {                                                                       \
        LIST_FIRST((head)) = NULL;                                             \
    } while (0)

#define LIST_INSERT_HEAD(head, elm, field)                                     \
    do {                                                                       \
        if (((elm)->field.le_next = (head)->lh_first) != NULL) {               \
            (head)->lh_first->field.le_prev = &(elm)->field.le_next;           \
        }                                                                      \
        (head)->lh_first = (elm);                                              \
        (elm)->field.le_prev = &(head)->lh_first;                              \
    } while (0)

#define LIST_INSERT_AFTER(listelm, elm, field)                                 \
    do {                                                                       \
        if (((elm)->field.le_next = (listelm)->field.le_next) != NULL) {       \
            (listelm)->field.le_next->field.le_prev =                          \
                &(elm)->field.le_next;                                         \
        }                                                                      \
        (listelm)->field.le_next = (elm);                                      \
        (elm)->field.le_prev = &(listelm)->field.le_next;                      \
    } while (0)

#define LIST_REMOVE(elm, field)                                                \
    do {                                                                       \
        if ((elm)->field.le_next != NULL) {                                    \
            (elm)->field.le_next->field.le_prev = (elm)->field.le_prev;        \
        }                                                                      \
        *(elm)->field.le_prev = (elm)->field.le_next;                          \
    } while (0)

#define LIST_FOREACH(var, head, field)                                         \
    for ((var) = LIST_FIRST((head)); (var) != NULL;                             \
         (var) = LIST_NEXT((var), field))

#define LIST_FOREACH_SAFE(var, head, field, tvar)                              \
    for ((var) = LIST_FIRST((head));                                           \
         (var) != NULL && ((tvar) = LIST_NEXT((var), field), 1);               \
         (var) = (tvar))

#endif
