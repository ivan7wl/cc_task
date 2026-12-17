// SPDX-License-Identifier: Apache-2.0

// cc_list.h is an intrusive doubly linked list, faster than Linux kernel's list_head and BSD TAILQ.
// Use it just the way you use list_head.
//
// cc_list.h is part of cc_task, the async/await C coroutine library.
// https://github.com/ivan7wl/cc_task

#ifndef CC_LIST_H
#define CC_LIST_H

// list head and node type
// type: the type of the entry (container) struct, which has this struct as a field
// next: points to next entry (container)
// prev: points to previous entry (container)
#define cc_list_head_t(type)                                                                                   \
    struct _ ## type ## _list_node_t                                                                           \
    {                                                                                                          \
        union { struct type *next; __UINTPTR_TYPE__ next_u; };                                                 \
        union { struct type *prev; __UINTPTR_TYPE__ prev_u; };                                                 \
    }

//-------------------------------------------------------------------------------------------------------

// get container (entry) type
#define cc_list_type(head)                  __typeof__(*((head)->next))

// get byte offset of list node field inside container
#define cc_list_off(head, field)            __builtin_offsetof(cc_list_type(head), field)

// get shadow container scalar address of list head
#define cc_list_entry(head, field)          ((__UINTPTR_TYPE__)(head) - cc_list_off(head, field))

// get list node pointer from container scalar address
#define cc_list_node(head, addr, field)     ((__typeof__(head))((addr) + cc_list_off(head, field)))

#define cc_list_first(head)                 ((head)->next)

#define cc_list_last(head)                  ((head)->prev)

#define cc_list_next(entry, field)          ((entry)->field.next)

#define cc_list_prev(entry, field)          ((entry)->field.prev)

//-------------------------------------------------------------------------------------------------------

// init a list head, field is the field name of node in container struct
#define cc_list_init(head, field)           ({                                                                 \
                                                __typeof__(head) _h = (head);                                  \
                                                _h->next_u = _h->prev_u = cc_list_entry(_h, field);            \
                                            })

#define CC_LIST_HEAD_INIT(head, field)      { { .next_u = cc_list_entry(&(head), field) },                     \
                                              { .prev_u = cc_list_entry(&(head), field) } }

#define cc_list_is_empty(head, field)       ({                                                                 \
                                                __typeof__(head) _h = (head);                                  \
                                                _h->next_u == cc_list_entry(_h, field);                        \
                                            })

// insert entry b between a and c
#define cc_list_insert(a, b, c, field)      do                                                                 \
                                            {                                                                  \
                                                __typeof__(a) _a = (a);                                        \
                                                __typeof__(b) _b = (b);                                        \
                                                __typeof__(c) _c = (c);                                        \
                                                __typeof__(&_b->field) _an = &_a->field;                       \
                                                __typeof__(&_b->field) _bn = &_b->field;                       \
                                                __typeof__(&_b->field) _cn = &_c->field;                       \
                                                _bn->next_u = (__UINTPTR_TYPE__)_c;                            \
                                                _bn->prev_u = (__UINTPTR_TYPE__)_a;                            \
                                                _an->next_u = (__UINTPTR_TYPE__)_b;                            \
                                                _cn->prev_u = (__UINTPTR_TYPE__)_b;                            \
                                            } while (0)

// delete entry from list
#define cc_list_del(entry, field)           do                                                                 \
                                            {                                                                  \
                                                __typeof__(entry) _e = (entry);                                \
                                                __typeof__(&_e->field) _en = &_e->field;                       \
                                                __typeof__(_en) _p = cc_list_node(_en, _en->prev_u, field);    \
                                                __typeof__(_en) _n = cc_list_node(_en, _en->next_u, field);    \
                                                _p->next_u = _en->next_u;                                      \
                                                _n->prev_u = _en->prev_u;                                      \
                                            } while (0)

// add entry to the first of list
#define cc_list_add(head, entry, field)     do                                                                 \
                                            {                                                                  \
                                                __typeof__(head) _h  = (head);                                 \
                                                __typeof__(entry) _e = (entry);                                \
                                                __typeof__(_h) _en   = &_e->field;                             \
                                                __typeof__(_h) _n    = cc_list_node(_h, _h->next_u, field);    \
                                                _en->next_u = _h->next_u;                                      \
                                                _en->prev_u = cc_list_entry(_h, field);                        \
                                                _h->next_u  = (__UINTPTR_TYPE__)_e;                            \
                                                _n->prev_u  = (__UINTPTR_TYPE__)_e;                            \
                                            } while (0)

// add entry to the last of list
#define cc_list_add_tail(h, e, f)           do                                                                 \
                                            {                                                                  \
                                                __typeof__(h) _h   = (h);                                      \
                                                __typeof__(e) _e   = (e);                                      \
                                                __typeof__(_h) _en = &_e->f;                                   \
                                                __typeof__(_h) _p  = cc_list_node(_h, _h->prev_u, f);          \
                                                _en->next_u = cc_list_entry(_h, f);                            \
                                                _en->prev_u = _h->prev_u;                                      \
                                                _p->next_u  = (__UINTPTR_TYPE__)_e;                            \
                                                _h->prev_u  = (__UINTPTR_TYPE__)_e;                            \
                                            } while (0)

//-------------------------------------------------------------------------------------------------------
// list iterators:
// h: list head
// i: iterator variable, the list entry type
// t: temp variable, the list entry type
// f: field name

#define cc_list_foreach(h, i, f)                    for ((i) = cc_list_first(h);                               \
                                                         (__UINTPTR_TYPE__)(i) != cc_list_entry(h, f);         \
                                                         (i) = cc_list_next(i, f))

#define cc_list_foreach_safe(h, i, t, f)            for ((i) = cc_list_first(h);                               \
                                                         (__UINTPTR_TYPE__)(i) != cc_list_entry(h, f) &&       \
                                                         ((t) = cc_list_next(i, f), 1);                        \
                                                         (i) = (t))

#define cc_list_foreach_reverse(h, i, f)            for ((i) = cc_list_last(h);                                \
                                                         (__UINTPTR_TYPE__)(i) != cc_list_entry(h, f);         \
                                                         (i) = cc_list_prev(i, f))

#define cc_list_foreach_reverse_safe(h, i, t, f)    for ((i) = cc_list_last(h);                                \
                                                         (__UINTPTR_TYPE__)(i) != cc_list_entry(h, f) &&       \
                                                         ((t) = cc_list_prev(i, f), 1);                        \
                                                         (i) = (t))

#endif // CC_LIST_H
