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
// next: scalar address of next entry (container); _next_p is only for type deduction & debugging
// prev: scalar address of previous entry (container); _prev_p is only for type deduction & debugging
#define cc_list_head_t(type)                                                                                   \
    struct _ ## type ## _list_node_t                                                                           \
    {                                                                                                          \
        union { __UINTPTR_TYPE__ next; struct type *_next_p; };                                                \
        union { __UINTPTR_TYPE__ prev; struct type *_prev_p; };                                                \
    }

//-------------------------------------------------------------------------------------------------------

// get container (entry) type
#define cc_list_type(head)                  __typeof__(*((head)->_next_p))

// get byte offset of list node field inside container
#define cc_list_off(head, field)            __builtin_offsetof(cc_list_type(head), field)

// get shadow container scalar address of list head
#define cc_list_entry(head, field)          ((__UINTPTR_TYPE__)(head) - cc_list_off(head, field))

// get list node pointer from container scalar address
#define cc_list_node(head, addr, field)     ((__typeof__(head))((__UINTPTR_TYPE__)(addr) + cc_list_off(head, field)))

#define cc_list_first(head)                 ((cc_list_type(head) *)((head)->next))

#define cc_list_last(head)                  ((cc_list_type(head) *)((head)->prev))

#define cc_list_next(entry, field)          ((__typeof__(entry))((entry)->field.next))

#define cc_list_prev(entry, field)          ((__typeof__(entry))((entry)->field.prev))

//-------------------------------------------------------------------------------------------------------

// init a list head, field is the field name of node in container struct
#define cc_list_init(head, field)           ({                                                                 \
                                                __typeof__(head) _h = (head);                                  \
                                                _h->next = _h->prev = cc_list_entry(_h, field);                \
                                            })

#define CC_LIST_HEAD_INIT(head, field)      { { cc_list_entry(&(head), field) },                               \
                                              { cc_list_entry(&(head), field) } }

#define cc_list_is_empty(head, field)       ({                                                                 \
                                                __typeof__(head) _h = (head);                                  \
                                                _h->next == cc_list_entry(_h, field);                          \
                                            })

// insert entry b between a and c
#define cc_list_insert(a, b, c, field)      do                                                                 \
                                            {                                                                  \
                                                __typeof__(a) _a = (a);                                        \
                                                __typeof__(b) _b = (b);                                        \
                                                __typeof__(c) _c = (c);                                        \
                                                __typeof__(&_b->field) _bn = &_b->field;                       \
                                                __typeof__(_bn) _an = cc_list_node(_bn, _a, field);            \
                                                __typeof__(_bn) _cn = cc_list_node(_bn, _c, field);            \
                                                _bn->next = (__UINTPTR_TYPE__)_c;                              \
                                                _bn->prev = (__UINTPTR_TYPE__)_a;                              \
                                                _an->next = (__UINTPTR_TYPE__)_b;                              \
                                                _cn->prev = (__UINTPTR_TYPE__)_b;                              \
                                            } while (0)

// delete entry from list
#define cc_list_del(entry, field)           do                                                                 \
                                            {                                                                  \
                                                __typeof__(entry) _e = (entry);                                \
                                                __typeof__(&_e->field) _en = &_e->field;                       \
                                                __UINTPTR_TYPE__ _pu = _en->prev;                              \
                                                __UINTPTR_TYPE__ _nu = _en->next;                              \
                                                __typeof__(_en) _p = cc_list_node(_en, _pu, field);            \
                                                __typeof__(_en) _n = cc_list_node(_en, _nu, field);            \
                                                _p->next = _nu;                                                \
                                                _n->prev = _pu;                                                \
                                            } while (0)

// add entry to the first of list
#define cc_list_add(head, entry, field)     do                                                                 \
                                            {                                                                  \
                                                __typeof__(head) _h  = (head);                                 \
                                                __typeof__(entry) _e = (entry);                                \
                                                __typeof__(_h) _en   = &_e->field;                             \
                                                __UINTPTR_TYPE__ _nu = _h->next;                               \
                                                __typeof__(_h) _n    = cc_list_node(_h, _nu, field);           \
                                                _en->next = _nu;                                               \
                                                _en->prev = cc_list_entry(_h, field);                          \
                                                _h->next  = (__UINTPTR_TYPE__)_e;                              \
                                                _n->prev  = (__UINTPTR_TYPE__)_e;                              \
                                            } while (0)

// add entry to the last of list
#define cc_list_add_tail(h, e, f)           do                                                                 \
                                            {                                                                  \
                                                __typeof__(h) _h   = (h);                                      \
                                                __typeof__(e) _e   = (e);                                      \
                                                __typeof__(_h) _en = &_e->f;                                   \
                                                __UINTPTR_TYPE__ _pu = _h->prev;                               \
                                                __typeof__(_h) _p    = cc_list_node(_h, _pu, f);               \
                                                _en->next = cc_list_entry(_h, f);                              \
                                                _en->prev = _pu;                                               \
                                                _p->next  = (__UINTPTR_TYPE__)_e;                              \
                                                _h->prev  = (__UINTPTR_TYPE__)_e;                              \
                                            } while (0)

// move every entry of src onto the head of dst; src head is left unchanged
#define cc_list_splice(dst, src, field)     do                                                                 \
                                            {                                                                  \
                                                __typeof__(dst) _d = (dst);                                    \
                                                __typeof__(src) _s = (src);                                    \
                                                if (_d != _s && !cc_list_is_empty(_s, field))                  \
                                                {                                                              \
                                                    __UINTPTR_TYPE__ _de = cc_list_entry(_d, field);           \
                                                    __UINTPTR_TYPE__ _fu = _s->next;                           \
                                                    __UINTPTR_TYPE__ _lu = _s->prev;                           \
                                                    __UINTPTR_TYPE__ _nu = _d->next;                           \
                                                    __typeof__(_d) _fn   = cc_list_node(_d, _fu, field);       \
                                                    __typeof__(_d) _ln   = cc_list_node(_d, _lu, field);       \
                                                    __typeof__(_d) _nn   = cc_list_node(_d, _nu, field);       \
                                                    _d->next  = _fu;                                           \
                                                    _fn->prev = _de;                                           \
                                                    _ln->next = _nu;                                           \
                                                    _nn->prev = _lu;                                           \
                                                }                                                              \
                                            } while (0)

//-------------------------------------------------------------------------------------------------------
// list iterators:
// h: list head
// i: iterator variable, the list entry type
// f: field name

#define cc_list_foreach(h, i, f)                    for (__UINTPTR_TYPE__ _iu = (h)->next;                     \
                                                         _iu != cc_list_entry(h, f) &&                         \
                                                         ((i) = (__typeof__(i))_iu, 1);                        \
                                                         _iu = (i)->f.next)

#define cc_list_foreach_safe(h, i, f)               for (__UINTPTR_TYPE__ _iu = (h)->next, _tu = 0;            \
                                                         _iu != cc_list_entry(h, f) &&                         \
                                                         ((i) = (__typeof__(i))_iu, _tu = (i)->f.next, 1);     \
                                                         _iu = _tu)

#define cc_list_foreach_reverse(h, i, f)            for (__UINTPTR_TYPE__ _iu = (h)->prev;                     \
                                                         _iu != cc_list_entry(h, f) &&                         \
                                                         ((i) = (__typeof__(i))_iu, 1);                        \
                                                         _iu = (i)->f.prev)

#define cc_list_foreach_reverse_safe(h, i, f)       for (__UINTPTR_TYPE__ _iu = (h)->prev, _tu = 0;            \
                                                         _iu != cc_list_entry(h, f) &&                         \
                                                         ((i) = (__typeof__(i))_iu, _tu = (i)->f.prev, 1);     \
                                                         _iu = _tu)

#endif // CC_LIST_H
