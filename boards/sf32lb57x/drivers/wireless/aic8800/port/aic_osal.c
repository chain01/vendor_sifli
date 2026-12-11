/****************************************************************************
 * arch/arm/src/sf32lb57x/sf57_aic_osal.c
 *
 * NuttX OS adaptation for the AIC8800 release host library.
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdbool.h>
#include <stdint.h>
#include <nuttx/clock.h>
#include <nuttx/kmalloc.h>
#include <nuttx/mutex.h>
#include <nuttx/nuttx.h>
#include <nuttx/queue.h>
#include <nuttx/sched.h>
#include <nuttx/semaphore.h>
#include <nuttx/signal.h>
#include <nuttx/spinlock.h>
#include <nuttx/wqueue.h>

#include <errno.h>
#include <syslog.h>
#include <fcntl.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>

#include "aic_cfg.h"
#include "aic_log.h"
#include "rtos_port.h"

struct aic_sem_s { sem_t sem; int maximum; };
struct aic_mutex_s { mutex_t mutex; };
struct aic_queue_s
{
  spinlock_t lock;
  sem_t read_sem;
  sem_t write_sem;
  uint8_t *data;
  uint16_t item_size;
  uint16_t capacity;
  uint16_t head;
  uint16_t tail;
  uint16_t count;
};
struct aic_event_s { spinlock_t lock; sem_t changed; uint32_t bits; };
struct aic_timer_s
{
  struct work_s work;
  mutex_t lock;
  rtos_timer_fct callback;
  void *arg;
  uint32_t period;
  bool active;
};
struct aic_task_s
{
  struct dq_entry_s node;
  pid_t pid;
  rtos_task_fct func;
  void *arg;
  sem_t notification;
  spinlock_t lock;
  uint32_t notify_bits;
  bool notification_ready;
  volatile bool exited;
  char name[CONFIG_TASK_NAME_SIZE];
};
struct aic_task_start_s { struct aic_task_s *task; sem_t ready; };

/* AIC driver defines priorities in RT-Thread convention (smaller value = higher
 * priority: sdio_datrx=25, fhost_rx=26, fhost_tx=30, cli_cmd=39).
 * Map into NuttX priority space (larger = higher, above default NSH=100).
 */
static int aic_to_nuttx_prio(int aic_prio)
{
  int prio = 155 - aic_prio;
  if (prio < 105) prio = 105;
  if (prio > 160) prio = 160;
  return prio;
}

static int nuttx_to_aic_prio(int nuttx_prio)
{
  int prio = 155 - nuttx_prio;
  return prio < 1 ? 1 : prio;
}



static dq_queue_t g_tasks;
static spinlock_t g_tasks_lock = SP_UNLOCKED;

static int aic_sem_wait(sem_t *sem, int timeout_ms)
{
  if (timeout_ms < 0) return nxsem_wait_uninterruptible(sem);
  if (timeout_ms == 0) return nxsem_trywait(sem);
  return nxsem_tickwait_uninterruptible(sem, MSEC2TICK(timeout_ms));
}

static struct aic_task_s *aic_task_by_pid(pid_t pid)
{
  struct aic_task_s *task;
  irqstate_t flags = spin_lock_irqsave(&g_tasks_lock);
  for (struct dq_entry_s *entry = dq_peek(&g_tasks); entry; entry = dq_next(entry))
    {
      task = container_of(entry, struct aic_task_s, node);
      if (task->pid == pid)
        {
          spin_unlock_irqrestore(&g_tasks_lock, flags);
          return task;
        }
    }
  spin_unlock_irqrestore(&g_tasks_lock, flags);
  return NULL;
}

static int aic_task_entry(int argc, char *argv[])
{
  struct aic_task_start_s *start;
  struct aic_task_s *task;
  (void)argc;

  start = (struct aic_task_start_s *)(uintptr_t)strtoul(argv[1], NULL, 16);
  nxsem_wait_uninterruptible(&start->ready);
  task = start->task;
  nxsem_destroy(&start->ready);
  kmm_free(start);
  task->func(task->arg);
  task->exited = true;
  return 0;
}

static int aic_task_create(rtos_task_fct func, const char *name,
                           uint16_t stack_words, void *arg, rtos_prio priority,
                           rtos_task_handle *result)
{
  struct aic_task_s *task;
  struct aic_task_start_s *start;
  char pointer[20];
  char *argv[2];
  int pid;
  int prio = priority;

  if (!func || !result || !stack_words) return -EINVAL;
  task = kmm_zalloc(sizeof(*task));
  start = kmm_malloc(sizeof(*start));
  if (!task || !start)
    {
      kmm_free(task);
      kmm_free(start);
      return -ENOMEM;
    }

  task->func = func;
  task->arg = arg;
  strlcpy(task->name, name ? name : "aic", sizeof(task->name));
  start->task = task;
  nxsem_init(&start->ready, 0, 0);
  prio = aic_to_nuttx_prio(prio);
  snprintf(pointer, sizeof(pointer), "%lx", (unsigned long)(uintptr_t)start);
  argv[0] = pointer;
  argv[1] = NULL;
  pid = task_create(task->name, prio, stack_words * sizeof(uint32_t),
                    aic_task_entry, argv);
  if (pid < 0)
    {
      nxsem_destroy(&start->ready);
      kmm_free(start);
      kmm_free(task);
      return -errno;
    }

  task->pid = pid;
  irqstate_t flags = spin_lock_irqsave(&g_tasks_lock);
  dq_addlast(&task->node, &g_tasks);
  spin_unlock_irqrestore(&g_tasks_lock, flags);
  *result = task;
  nxsem_post(&start->ready);
  return 0;
}

void *aicwf_rtos_malloc(uint32_t size) { return size ? kmm_malloc(size) : NULL; }
void *aicwf_rtos_calloc(uint32_t count, uint32_t size)
{
  if (!count || !size || count > SIZE_MAX / size) return NULL;
  return kmm_zalloc((size_t)count * size);
}
void aicwf_rtos_free(void *ptr) { kmm_free(ptr); }

unsigned long aicwf_rtos_now(bool isr)
{
  (void)isr;
  return TICK2MSEC(clock_systime_ticks());
}
void aicwf_rtos_msleep(uint32_t ms) { nxsig_usleep(ms * 1000u); }
void aicwf_rtos_udelay(unsigned int us) { up_udelay(us); }
int aicwf_time_get(enum time_origin_t origin, uint32_t *sec, uint32_t *usec)
{
  struct timespec ts;
  if (clock_gettime(origin == SINCE_EPOCH ? CLOCK_REALTIME : CLOCK_MONOTONIC,
                    &ts) < 0) return -errno;
  if (sec) *sec = ts.tv_sec;
  if (usec) *usec = ts.tv_nsec / 1000;
  return 0;
}
void aicwf_random_init(void) { }
uint8_t aicwf_random_byte(void)
{
  uint8_t value = 0;
  if (getrandom(&value, sizeof(value), 0) != sizeof(value)) { syslog(LOG_ERR, "aic_osal: getrandom failed\n"); return 0; }
  return value;
}

int aicwf_rtos_task_create(rtos_task_fct f, const char *n, int id,
                           uint16_t stack, void *arg, rtos_prio prio,
                           rtos_task_handle *out)
{
  (void)id;
  return aic_task_create(f, n, stack, arg, prio, out);
}
int aicwf_rtos_task_create_only(rtos_task_fct f, const char *n, int id,
                                uint16_t stack, void *arg, rtos_prio prio,
                                rtos_task_handle *out)
{
  return aicwf_rtos_task_create(f, n, id, stack, arg, prio, out);
}
void aicwf_rtos_task_delete(rtos_task_handle handle)
{
  struct aic_task_s *task = handle;
  if (!task) return;
  if (!task->exited) task_delete(task->pid);
  if (task->notification_ready) nxsem_destroy(&task->notification);
  irqstate_t flags = spin_lock_irqsave(&g_tasks_lock);
  dq_rem(&task->node, &g_tasks);
  spin_unlock_irqrestore(&g_tasks_lock, flags);
  kmm_free(task);
}
void aicwf_rtos_task_suspend(int ms)
{
  if (ms < 0) { for (;;) nxsig_usleep(1000000); }
  nxsig_usleep((useconds_t)ms * 1000u);
}
void aicwf_rtos_task_resume(rtos_task_handle handle) { (void)handle; }
int aicwf_rtos_task_init_notification(rtos_task_handle handle)
{
  struct aic_task_s *task = handle;
  if (!task) return -EINVAL;
  if (task->notification_ready) return 0;
  int ret = nxsem_init(&task->notification, 0, 0);
  if (ret == 0) task->notification_ready = true;
  return ret;
}
uint32_t aicwf_rtos_task_wait_notification(int timeout)
{
  struct aic_task_s *task = aic_task_by_pid(getpid());
  if (!task || !task->notification_ready ||
      aic_sem_wait(&task->notification, timeout) < 0) return 0;
  irqstate_t flags = spin_lock_irqsave(&task->lock);
  uint32_t bits = task->notify_bits;
  task->notify_bits = 0;
  spin_unlock_irqrestore(&task->lock, flags);
  return bits;
}
void aicwf_rtos_task_notify(rtos_task_handle handle, uint32_t value, bool isr)
{
  aicwf_rtos_task_notify_setbits(handle, value, isr);
}
void aicwf_rtos_task_notify_setbits(rtos_task_handle handle, uint32_t value, bool isr)
{
  struct aic_task_s *task = handle;
  (void)isr;
  if (!task || !task->notification_ready) return;
  irqstate_t flags = spin_lock_irqsave(&task->lock);
  task->notify_bits |= value;
  spin_unlock_irqrestore(&task->lock, flags);
  nxsem_post(&task->notification);
}
uint32_t aicwf_rtos_task_get_priority(rtos_task_handle handle)
{
  struct aic_task_s *task = handle;
  struct sched_param param;
  return task && sched_getparam(task->pid, &param) == 0 ? (uint32_t)nuttx_to_aic_prio(param.sched_priority) : 0;
}
void aicwf_rtos_task_set_priority(rtos_task_handle handle, uint32_t priority)
{
  struct aic_task_s *task = handle;
  struct sched_param param = {.sched_priority = aic_to_nuttx_prio((int)priority)};
  if (task) sched_setparam(task->pid, &param);
}
bool aicwf_rtos_task_isvalid(rtos_task_handle handle)
{
  struct aic_task_s *task = handle;
  return task && !task->exited;
}
rtos_task_handle aicwf_rtos_get_current_task(void)
{
  return (rtos_task_handle)(uintptr_t)getpid();
}
char *aicwf_rtos_get_task_name(void *ref) { (void)ref; return (char *)"nuttx"; }
void aicwf_rtos_mem_free_task(void *ref) { (void)ref; }

int aicwf_rtos_queue_create(int item_size, int capacity, rtos_queue *out,
                            const char *name)
{
  struct aic_queue_s *q;
  (void)name;
  if (item_size <= 0 || capacity <= 0 || !out) return -EINVAL;
  q = kmm_zalloc(sizeof(*q));
  if (!q) return -ENOMEM;
  q->data = kmm_malloc((size_t)item_size * capacity);
  if (!q->data)
    {
      kmm_free(q);
      return -ENOMEM;
    }
  q->item_size = item_size;
  q->capacity = capacity;
  spin_lock_init(&q->lock);
  nxsem_init(&q->read_sem, 0, 0);
  nxsem_init(&q->write_sem, 0, capacity);
  *out = q;
  return 0;
}
void aicwf_rtos_queue_delete(rtos_queue handle)
{
  struct aic_queue_s *q = handle;
  if (!q) return;
  nxsem_destroy(&q->read_sem);
  nxsem_destroy(&q->write_sem);
  kmm_free(q->data);
  kmm_free(q);
}
bool aicwf_rtos_queue_is_empty(rtos_queue handle)
{
  struct aic_queue_s *q = handle;
  if (!q) return true;
  irqstate_t f = spin_lock_irqsave(&q->lock);
  bool empty = q->count == 0;
  spin_unlock_irqrestore(&q->lock, f);
  return empty;
}
bool aicwf_rtos_queue_is_full(rtos_queue handle)
{
  struct aic_queue_s *q = handle;
  if (!q) return true;
  irqstate_t f = spin_lock_irqsave(&q->lock);
  bool full = q->count == q->capacity;
  spin_unlock_irqrestore(&q->lock, f);
  return full;
}
int aicwf_rtos_queue_cnt(rtos_queue handle)
{
  struct aic_queue_s *q = handle;
  if (!q) return 0;
  irqstate_t f = spin_lock_irqsave(&q->lock);
  int count = q->count;
  spin_unlock_irqrestore(&q->lock, f);
  return count;
}
static int aic_queue_io(struct aic_queue_s *q, uint32_t size, void *msg,
                        int timeout, bool write, bool isr)
{
  if (!q || !msg || size > q->item_size) return -EINVAL;
  sem_t *sem = write ? &q->write_sem : &q->read_sem;
  int ret = isr ? nxsem_trywait(sem) : aic_sem_wait(sem, timeout);
  if (ret < 0) return ret;

  irqstate_t f = spin_lock_irqsave(&q->lock);
  if (write)
    {
      uint8_t *dst = q->data + (size_t)q->tail * q->item_size;
      memcpy(dst, msg, size);
      if (size < q->item_size) memset(dst + size, 0, q->item_size - size);
      q->tail = (q->tail + 1) % q->capacity;
      q->count++;
    }
  else
    {
      uint8_t *src = q->data + (size_t)q->head * q->item_size;
      memcpy(msg, src, size);
      q->head = (q->head + 1) % q->capacity;
      q->count--;
    }
  spin_unlock_irqrestore(&q->lock, f);
  nxsem_post(write ? &q->read_sem : &q->write_sem);
  return 0;
}
int aicwf_rtos_queue_write(rtos_queue q, uint32_t size, void *msg, int timeout,
                           bool isr)
{
  return aic_queue_io(q, size, msg, timeout, true, isr);
}
int aicwf_rtos_queue_write_intimer(rtos_queue q, uint32_t size, void *msg,
                                   int timeout, bool isr)
{
  return aicwf_rtos_queue_write(q, size, msg, timeout, isr);
}
int aicwf_rtos_queue_read(rtos_queue q, uint32_t size, void *msg, int timeout,
                          bool isr)
{
  return aic_queue_io(q, size, msg, timeout, false, isr);
}

int aicwf_rtos_semaphore_create(rtos_semaphore *out, const char *name,
                                int max_count, int initial)
{
  struct aic_sem_s *sem;
  (void)name;
  if (!out || max_count <= 0 || initial < 0 || initial > max_count) return -EINVAL;
  sem = kmm_zalloc(sizeof(*sem));
  if (!sem) return -ENOMEM;
  sem->maximum = max_count;
  int ret = nxsem_init(&sem->sem, 0, initial);
  if (ret < 0) { kmm_free(sem); return ret; }
  *out = sem;
  return 0;
}
int aicwf_rtos_semaphore_create_only(rtos_semaphore *out, const char *name,
                                     int max_count, int initial)
{
  return aicwf_rtos_semaphore_create(out, name, max_count, initial);
}
int aicwf_rtos_semaphore_get_count(rtos_semaphore handle)
{
  struct aic_sem_s *sem = handle;
  int count = 0;
  if (sem) nxsem_get_value(&sem->sem, &count);
  /* NuttX reports negative values when threads are blocked waiting;
   * FreeRTOS/RT-Thread callers expect 0 when no tokens are available.
   */
  return count > 0 ? count : 0;
}
int aicwf_rtos_semaphore_get_count_fromisr(rtos_semaphore handle)
{
  return aicwf_rtos_semaphore_get_count(handle);
}
void aicwf_rtos_semaphore_delete(rtos_semaphore handle)
{
  struct aic_sem_s *sem = handle;
  if (sem) { nxsem_destroy(&sem->sem); kmm_free(sem); }
}
int aicwf_rtos_semaphore_wait(rtos_semaphore handle, int timeout)
{
  struct aic_sem_s *sem = handle;
  return sem ? aic_sem_wait(&sem->sem, timeout) : -EINVAL;
}
int aicwf_rtos_semaphore_signal(rtos_semaphore handle, bool isr)
{
  struct aic_sem_s *sem = handle;
  int count = 0;
  (void)isr;
  if (!sem) return -EINVAL;
  nxsem_get_value(&sem->sem, &count);
  return count >= sem->maximum ? 0 : nxsem_post(&sem->sem);
}

static void aic_timer_worker(void *arg)
{
  struct aic_timer_s *timer = arg;
  rtos_timer_fct callback;
  void *cbarg;
  uint32_t period;
  nxmutex_lock(&timer->lock);
  if (!timer->active) { nxmutex_unlock(&timer->lock); return; }
  callback = timer->callback;
  cbarg = timer->arg;
  period = timer->period;
  if (!period) timer->active = false;
  nxmutex_unlock(&timer->lock);
  callback(cbarg);
  if (period)
    {
      bool still_active;
      nxmutex_lock(&timer->lock);
      still_active = timer->active;
      nxmutex_unlock(&timer->lock);
      if (still_active)
        {
          work_queue_next(LPWORK, &timer->work, aic_timer_worker, timer,
                          MSEC2TICK(period));
        }
    }
}
int aicwf_rtos_timer_create(rtos_timer *out, char *name)
{
  struct aic_timer_s *timer;
  (void)name;
  if (!out) return -EINVAL;
  timer = kmm_zalloc(sizeof(*timer));
  if (!timer) return -ENOMEM;
  nxmutex_init(&timer->lock);
  *out = timer;
  return 0;
}
int aicwf_rtos_timer_start(rtos_timer handle, uint32_t initial,
                           uint32_t period, rtos_timer_fct cb, void *arg)
{
  struct aic_timer_s *timer = handle;
  if (!timer || !cb) return -EINVAL;
  nxmutex_lock(&timer->lock);
  timer->callback = cb;
  timer->arg = arg;
  timer->period = period;
  timer->active = true;
  nxmutex_unlock(&timer->lock);
  return work_queue(LPWORK, &timer->work, aic_timer_worker, timer,
                    MSEC2TICK(initial));
}
int aicwf_rtos_timer_get_status(rtos_timer handle, rtos_timer_status *status)
{
  struct aic_timer_s *timer = handle;
  if (!timer || !status) return -EINVAL;
  nxmutex_lock(&timer->lock);
  *status = timer->active ? AIC_RTOS_TIMER_STATUS_ACTIVE :
                            AIC_RTOS_TIMER_STATUS_INACTIVE;
  nxmutex_unlock(&timer->lock);
  return 0;
}
int aicwf_rtos_timer_stop(rtos_timer handle)
{
  struct aic_timer_s *timer = handle;
  if (!timer) return -EINVAL;
  nxmutex_lock(&timer->lock);
  timer->active = false;
  nxmutex_unlock(&timer->lock);
  return work_cancel_sync(LPWORK, &timer->work);
}
int aicwf_rtos_timer_delete(rtos_timer handle)
{
  struct aic_timer_s *timer = handle;
  if (!timer) return -EINVAL;
  aicwf_rtos_timer_stop(timer);
  nxmutex_destroy(&timer->lock);
  kmm_free(timer);
  return 0;
}

int aicwf_rtos_mutex_create(rtos_mutex *out, const char *name)
{
  struct aic_mutex_s *m;
  (void)name;
  if (!out) return -EINVAL;
  m = kmm_malloc(sizeof(*m));
  if (!m) return -ENOMEM;
  int ret = nxmutex_init(&m->mutex);
  if (ret < 0) { kmm_free(m); return ret; }
  *out = m;
  return 0;
}
int aicwf_rtos_mutex_create_only(rtos_mutex *out, const char *name)
{
  return aicwf_rtos_mutex_create(out, name);
}
void aicwf_rtos_mutex_delete(rtos_mutex handle)
{
  struct aic_mutex_s *m = handle;
  if (m) { nxmutex_destroy(&m->mutex); kmm_free(m); }
}
int aicwf_rtos_mutex_lock(rtos_mutex handle, int timeout)
{
  struct aic_mutex_s *m = handle;
  (void)timeout;
  return m ? nxmutex_lock(&m->mutex) : -EINVAL;
}
int aicwf_rtos_mutex_unlock(rtos_mutex handle)
{
  struct aic_mutex_s *m = handle;
  return m ? nxmutex_unlock(&m->mutex) : -EINVAL;
}
uint32_t aicwf_rtos_critical_enter(void)
{
  return enter_critical_section();
}
void aicwf_rtos_critical_exit(uint32_t state)
{
  leave_critical_section((irqstate_t)state);
}

int aicwf_rtos_event_group_create(rtos_event_group *out)
{
  struct aic_event_s *event;
  if (!out) return -EINVAL;
  event = kmm_zalloc(sizeof(*event));
  if (!event) return -ENOMEM;
  spin_lock_init(&event->lock);
  nxsem_init(&event->changed, 0, 0);
  *out = event;
  return 0;
}
void aicwf_rtos_event_group_delete(rtos_event_group handle)
{
  struct aic_event_s *event = handle;
  if (event) { nxsem_destroy(&event->changed); kmm_free(event); }
}
uint32_t aicwf_rtos_event_group_get_bits(rtos_event_group handle, bool isr)
{
  struct aic_event_s *event = handle;
  uint32_t bits;
  (void)isr;
  if (!event) return 0;
  irqstate_t f = spin_lock_irqsave(&event->lock);
  bits = event->bits;
  spin_unlock_irqrestore(&event->lock, f);
  return bits;
}
uint32_t aicwf_rtos_event_group_wait_bits(rtos_event_group handle, uint32_t mask,
                                          bool clear, bool all, int timeout)
{
  struct aic_event_s *event = handle;
  clock_t start = clock_systime_ticks();
  if (!event) return 0;
  for (;;)
    {
      irqstate_t f = spin_lock_irqsave(&event->lock);
      uint32_t bits = event->bits;
      bool ready = all ? (bits & mask) == mask : (bits & mask) != 0;
      if (ready && clear) event->bits &= ~mask;
      spin_unlock_irqrestore(&event->lock, f);
      if (ready || timeout == 0) return ready ? bits : 0;
      int remaining = timeout;
      if (timeout > 0)
        {
          clock_t elapsed = TICK2MSEC(clock_systime_ticks() - start);
          if (elapsed >= timeout) return 0;
          remaining -= elapsed;
        }
      if (aic_sem_wait(&event->changed, remaining) < 0 && timeout >= 0)
        return 0;
    }
}
uint32_t aicwf_rtos_event_group_set_bits(rtos_event_group handle,
                                         uint32_t bits, bool isr)
{
  struct aic_event_s *event = handle;
  if (!event) return 0;
  irqstate_t f = spin_lock_irqsave(&event->lock);
  event->bits |= bits;
  uint32_t result = event->bits;
  spin_unlock_irqrestore(&event->lock, f);
  nxsem_post(&event->changed);
  (void)isr;
  return result;
}

void aicwf_rtos_mem_cur_cnt(uint32_t *total, uint32_t *freed, uint32_t *remain)
{
  if (total) *total = 0;
  if (freed) *freed = 0;
  if (remain) *remain = 0;
}
uint32_t aicwf_rtos_get_task_status(rtos_task_handle handle)
{
  struct aic_task_s *task = handle;
  return task == NULL || task->exited ? 4 : 3;
}
uint32_t aicwf_rtos_wait_task_suspend(rtos_task_handle handle)
{
  struct aic_task_s *task = handle;
  if (task && !task->exited)
    {
      task_delete(task->pid);
      task->exited = true;
    }
  return 0;
}
uint32_t aicwf_rtos_wait_task_suspend_only(rtos_task_handle handle)
{
  struct aic_task_s *task = handle;
  if (task && !task->exited) nxsig_usleep(1000);
  return 0;
}
void aicwf_rtos_wait_all_task_suspend(void)
{
  for (struct dq_entry_s *entry = dq_peek(&g_tasks); entry; entry = dq_next(entry))
    {
      struct aic_task_s *task = container_of(entry, struct aic_task_s, node);
      aicwf_rtos_wait_task_suspend(task);
    }
}
void aicwf_rtos_res_list_info_show(void) {}
void aicwf_rtos_remove_all(void) {}
void aicwf_rtos_net_mempush(void *p, uint32_t n, void *m, uint16_t t)
{ (void)p; (void)n; (void)m; (void)t; }
void aicwf_rtos_net_mempop(void *m, uint16_t t) { (void)m; (void)t; }
void aicwf_rtos_net_mem_free(void *m, uint16_t t) { (void)m; (void)t; }
void aicwf_rtos_mem_list_info(void) {}
/* Socket -> control port map.
 *
 * The host library binds a port to each control socket and resolves it when
 * delivering CFGRWNX events (scan results, connect status) to the WPA
 * supplicant.  The vendor platform keeps this in its resource list
 * (CONFIG_RTOS_RESLIST, enabled by default in aic_cfg.h); without it events
 * are dropped ("find sock port err") and STA connect times out.
 */

#define AIC_SOCKET_SLOTS 16
static struct aic_socket_port_s
{
  int sock;
  uint32_t port;
} g_socket_ports[AIC_SOCKET_SLOTS];
static bool g_socket_ports_ready;
static spinlock_t g_socket_ports_lock = SP_UNLOCKED;

static void aic_socket_ports_init(void)
{
  if (!g_socket_ports_ready)
    {
      for (int i = 0; i < AIC_SOCKET_SLOTS; i++)
        {
          g_socket_ports[i].sock = -1;
          g_socket_ports[i].port = 0;
        }

      g_socket_ports_ready = true;
    }
}

void aicwf_rtos_socket_push(int s, uint32_t p)
{
  irqstate_t flags = spin_lock_irqsave(&g_socket_ports_lock);
  int slot = -1;

  aic_socket_ports_init();

  for (int i = 0; i < AIC_SOCKET_SLOTS; i++)
    {
      if (g_socket_ports[i].sock == s)
        {
          slot = i;
          break;
        }

      if (slot < 0 && g_socket_ports[i].sock == -1)
        {
          slot = i;
        }
    }

  if (slot >= 0)
    {
      g_socket_ports[slot].sock = s;
      g_socket_ports[slot].port = p;
    }

  spin_unlock_irqrestore(&g_socket_ports_lock, flags);
}

void aicwf_rtos_socket_pop(int s)
{
  irqstate_t flags = spin_lock_irqsave(&g_socket_ports_lock);
  int slot = -1;

  aic_socket_ports_init();

  for (int i = 0; i < AIC_SOCKET_SLOTS; i++)
    {
      if (g_socket_ports[i].sock == s)
        {
          slot = i;
          break;
        }
    }

  if (slot >= 0)
    {
      g_socket_ports[slot].sock = -1;
      g_socket_ports[slot].port = 0;
    }

  spin_unlock_irqrestore(&g_socket_ports_lock, flags);
}

uint32_t aicwf_rtos_socket_find(int s)
{
  irqstate_t flags = spin_lock_irqsave(&g_socket_ports_lock);
  uint32_t port = 0;

  aic_socket_ports_init();

  for (int i = 0; i < AIC_SOCKET_SLOTS; i++)
    {
      if (g_socket_ports[i].sock == s)
        {
          port = g_socket_ports[i].port;
          break;
        }
    }

  spin_unlock_irqrestore(&g_socket_ports_lock, flags);
  return port;
}
OsResSt *aicwf_rtos_res_find_res(void *r, uint16_t t) { (void)r; (void)t; return NULL; }
