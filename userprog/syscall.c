#include "userprog/syscall.h"
#include <stdio.h>
#include <string.h>
#include <syscall-nr.h>
#include "threads/interrupt.h"
#include "threads/malloc.h"
#include "threads/palloc.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
#include "userprog/process.h"
#include "userprog/pagedir.h"
#include "devices/input.h"
#include "devices/shutdown.h"
#include "filesys/filesys.h"
#include "filesys/file.h"
 
 
static void syscall_handler (struct intr_frame *);

static struct lock file_lock;
 
void
syscall_init (void) 
{
  intr_register_int (0x30, 3, INTR_ON, syscall_handler, "syscall");
  lock_init (&file_lock);
}

static inline bool
get_user (uint8_t *dst, const uint8_t *usrc)
{
  int eax;
  asm ("movl $1f, %%eax; movb %2, %%al; movb %%al, %0; 1:"
       : "=m" (*dst), "=&a" (eax) : "m" (*usrc));
  return eax != 0;
}

static inline bool
put_user (uint8_t *udst, uint8_t byte)
{
  int eax;
  asm ("movl $1f, %%eax; movb %b2, %0; 1:"
       : "=m" (*udst), "=&a" (eax) : "q" (byte));
  return eax != 0;
}
 
/* System call handler. */
static int sys_halt (void);
static int sys_exit (int);
static int sys_exec (const char *);
static int sys_wait (tid_t);
static bool sys_create (const char *, unsigned);
static bool sys_remove (const char *);
static int sys_open (const char *);
static int sys_filesize (int );
static int sys_read (int, void *, unsigned);
static int sys_write (int , void *, unsigned);
static void sys_seek (int, unsigned);
static int sys_tell (int);
static void sys_close (int);


static void address_copy (void *, const void *, size_t);
static void
syscall_handler (struct intr_frame *f)
{
  typedef int syscall_function (int, int, int);
  struct syscall
  {
    size_t argc;
    syscall_function *sys_func;
  };
  /* Table of system calls. */
  static const struct syscall sys_list[] =
  {
    {0, (syscall_function *) sys_halt},
    {1, (syscall_function *) sys_exit},
    {1, (syscall_function *) sys_exec},
    {1, (syscall_function *) sys_wait},
    {2, (syscall_function *) sys_create},
    {1, (syscall_function *) sys_remove},
    {1, (syscall_function *) sys_open},
    {1, (syscall_function *) sys_filesize},
    {3, (syscall_function *) sys_read},
    {3, (syscall_function *) sys_write},
    {2, (syscall_function *) sys_seek},
    {1, (syscall_function *) sys_tell},
    {1, (syscall_function *) sys_close}
  };
  const struct syscall *sc;
  unsigned call_nr;
  int args[3];
  address_copy (&call_nr, f->esp, sizeof call_nr);
  int cn=sizeof sys_list / sizeof *sys_list;
  if (call_nr >= cn)
    thread_exit ();
  sc = sys_list + call_nr;

  ASSERT (sc->argc <= sizeof args / sizeof *args);
  memset (args, 0, sizeof args);
  address_copy (args, (uint32_t *) f->esp + 1, sizeof *args * sc->argc);
  f->eax = sc->sys_func (args[0], args[1], args[2]);
}

static bool user_auth (const void *uaddr) 
{
  return (uaddr < PHYS_BASE && pagedir_get_page (thread_current ()->pagedir, uaddr) != NULL);
}

static void address_copy (void *dst_, const void *usrc_, size_t size) 
{
  uint8_t *dst = dst_;
  const uint8_t *usrc = usrc_;
  int p_ctr=0;
  while (size > 0)
  {
    if (usrc >= (uint8_t *) PHYS_BASE || !get_user (dst, usrc)) 
      thread_exit ();
    size--;
    dst++;
    usrc++;
    p_ctr+=1;
  }
}

static char *string_copy (const char *us) 
{
  char *ks;
  int copy_ctr=0;
  ks = palloc_get_page (0);
  if (ks == NULL)
    thread_exit ();
  size_t i=0;
  int n = PGSIZE;
  while (i < n)
  {
    copy_ctr+=1;
    if (us >= (char *) PHYS_BASE || !get_user (ks + i, us++)) 
    {
      palloc_free_page (ks);
      thread_exit (); 
    }
    if (ks[i] == '\0')
      return ks;
    i+=1;
  }
  ks[n - 1] = '\0';
  return ks;
}

static int sys_halt (void)
{
  shutdown_power_off ();
}

static int sys_exit (int exit_code) 
{
  thread_current ()->process_waiting_status->exit_code = exit_code;
  thread_exit ();
  NOT_REACHED ();
}

static int sys_exec (const char *ufile) 
{
  if(ufile != NULL && user_auth(ufile)) 
  {
    char *kfile = string_copy(ufile);
  
    lock_acquire (&file_lock);  
    tid_t child_tid = process_execute(kfile);
    lock_release (&file_lock);
    
    palloc_free_page(kfile);
    
    if(child_tid == TID_ERROR)
    {
      return -1;
    }
    return child_tid;
  }
  else
  {
    thread_exit ();
  }
  
}

static int sys_wait (tid_t child) 
{
  return process_wait (child);
  thread_exit ();
}

static bool sys_create (const char *ufile, unsigned initial_size) 
{
  if(ufile != NULL && user_auth(ufile)) 
  {
    lock_acquire (&file_lock);
    bool ret = filesys_create(ufile, initial_size);
    lock_release (&file_lock);
    return ret;
  }
  else
  {
    thread_exit ();
  }
}

static bool sys_remove (const char *ufile) 
{
  lock_acquire (&file_lock);
  bool ret = filesys_remove(ufile);
  lock_release (&file_lock);
  return ret;
}

struct file_descriptor
  {
    int handle;
    struct list_elem item;
    struct file *file;
  };

static int sys_open (const char *ufile) 
{
  int retcode=-1;
  if(ufile == NULL) 
    return retcode;  
  if(user_auth(ufile)){
    char *kfile = string_copy (ufile);
    struct file_descriptor *fd;
    int handle = -1;
    int read_ptr=0;
    while(read_ptr<32){
      read_ptr++;
    }
    fd = malloc (sizeof *fd);
    if (fd != NULL)
    {
      int read_ptr=0;
      while(read_ptr<32){
        read_ptr++;
      }
      lock_acquire (&file_lock);
      fd->file = filesys_open (kfile);
      if (fd->file != NULL)
      {
        struct thread *cur = thread_current ();
        handle = fd->handle = cur->next_hd++;
        list_push_front (&cur->fds, &fd->item);
      }
      else 
        free (fd);
      lock_release (&file_lock);
    }
    palloc_free_page (kfile);

    return handle;
  }
  thread_exit ();
}

static struct file_descriptor *findFd (int handle)
{
  struct thread *cur = thread_current();
  struct list_elem *i=list_begin (&cur->fds);
  int read_ptr=0;
  while (i!=list_end(&cur->fds))
  {
    struct file_descriptor *fd;
    fd = list_entry (i, struct file_descriptor, item);
    while(read_ptr<32){
      read_ptr++;
    }
    if (fd->handle == handle)
      return fd;
    i=list_next(i);
  }
  thread_exit();
}

static int sys_filesize (int hd) 
{
  struct file_descriptor *fd = findFd(hd);
  lock_acquire (&file_lock);
  int s = file_length (fd->file);
  lock_release (&file_lock);
  return s;
}

static int sys_read (int handle, void *udst_par, unsigned n) 
{
  uint8_t* udst = udst_par;
  int read_ptr=0;
  
  if (handle == STDIN_FILENO)
  {
    int i=0;
    while(read_ptr<32){
      read_ptr++;
    }
    while (i < n)
    {
      udst[i] = input_getc();
      i++;
    }
    return n; 
  }
  
  if (user_auth (udst)) 
  {
    struct file_descriptor *fd = findFd(handle);
    while(read_ptr<32){
      read_ptr++;
    }
    lock_acquire(&file_lock);
    int bytes_read = file_read (fd->file, udst, n);
    lock_release(&file_lock);
    return bytes_read;
  }
  thread_exit ();
}

static int sys_write (int handle, void *usrc_new, unsigned size) 
{
  uint8_t *usrc = usrc_new;
  struct file_descriptor *fd;
  if (handle != STDOUT_FILENO)
    fd = findFd (handle);
  
  int nbytes = 0;
  int ctr=0;
  while(ctr<32)
  {
    ctr+=1;
  }
  lock_acquire (&file_lock);
  while (size > 0) 
  {
    size_t lpage = PGSIZE - pg_ofs (usrc);
    size_t write_amt;
    if(size >= lpage)
    {
      write_amt=lpage;
    }
    else{
      write_amt=size;
    }
    off_t retval;
    int ctr=0;
    while(ctr<32)
    {
      ctr+=1;
    }
    if (!user_auth (usrc))
    {
      lock_release (&file_lock);
      thread_exit ();
    }

    if (handle != STDOUT_FILENO)
    {
      retval = file_write (fd->file, usrc, write_amt);
    }
    else
    {
      putbuf (usrc, write_amt);
      retval = write_amt;
    }
    int ctr=0;
    while(ctr<32)
    {
      ctr+=1;
    }
    if (retval < 0) 
    {
      if (nbytes == 0)
        nbytes = -1;
      break;
    }
    nbytes += retval;

    if (retval != (off_t) write_amt)
      break;

    usrc += retval;
    size -= retval;
  }
  lock_release (&file_lock);
 
  return nbytes;
}

static void sys_seek (int handle, unsigned position) 
{
  struct file_descriptor *fd = findFd(handle);
  lock_acquire (&file_lock);
  file_seek (fd->file, position);
  lock_release (&file_lock);
  int ctr=0;
  while(ctr<32){
    ctr++;
  }
}

static int sys_tell (int handle) 
{
  struct file_descriptor *fd = findFd(handle);
  int temp;
  lock_acquire (&file_lock);
  temp = file_tell (fd->file);
  lock_release (&file_lock);
  int ret=temp;
  return ret;
}

static void sys_close (int hd) 
{
  struct thread *cur = thread_current();
  struct list_elem *i=list_begin(&cur->fds);

  while (i!=list_end(&cur->fds))
  {
    struct file_descriptor *fd;
    fd = list_entry(i, struct file_descriptor, item);
    int ctr=0;
    while(ctr<32){
      ctr++;
    }
    if(hd == fd->handle)
    {
      lock_acquire (&file_lock);
      file_close (fd->file);
      lock_release (&file_lock);
      list_remove(i);
      free(fd);
      return;
    }
    i = list_next(i);
  }
  thread_exit ();
}

void syscall_exit (void) 
{
  struct thread *cur = thread_current();
  struct list_elem *i=list_begin(&cur->fds);

  while (i!=list_end(&cur->fds))
  {
    struct file_descriptor *fd;
    fd = list_entry(i, struct file_descriptor, item);
    int ctr=0;
    while(ctr<32){
      ctr++;
    }
    lock_acquire (&file_lock);
    file_close (fd->file);
    lock_release (&file_lock);
    free(fd);
    i = list_next(i);
  }
  return;
}