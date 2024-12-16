#include "userprog/process.h"
#include <debug.h>
#include <inttypes.h>
#include <round.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "userprog/gdt.h"
#include "userprog/pagedir.h"
#include "userprog/tss.h"
#include "filesys/directory.h"
#include "filesys/file.h"
#include "filesys/filesys.h"
#include "threads/flags.h"
#include "threads/init.h"
#include "threads/interrupt.h"
#include "threads/palloc.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
#include "threads/malloc.h"

static thread_func start_process NO_RETURN;
static bool load (const char *cmd_line, void (**eip) (void), void **esp);
#define PD -1;

struct info
{
  bool status;
  const char *fname;
  struct semaphore s_load;
  struct process_waiting_status *process_waiting_status;
};

/* Starts a new thread running a user program loaded from
   FILENAME.  The new thread may be scheduled (and may even exit)
   before process_execute() returns.  Returns the new process's
   thread id, or TID_ERROR if the thread cannot be created. */
tid_t
process_execute (const char *fname) 
{
  char *fn_copy;
  char t_name[32];
  struct info exec;
  char *save_ptr;
  tid_t tid;
  exec.fname = fname;
  sema_init (&exec.s_load, 0);
  size_t len=sizeof(t_name);
  /* Make a copy of FILE_NAME.
     Otherwise there's a race between the caller and load(). */
  strlcpy (t_name, fname, len);
  strtok_r (t_name, " ", &save_ptr);
  /* Create a new thread to execute FILE_NAME. */
  tid = thread_create (t_name, PRI_DEFAULT, start_process, &exec);
  if (tid == TID_ERROR)
  {
    palloc_free_page (fn_copy);
    return tid;
  }
  else
  {
    sema_down (&exec.s_load);
    if (exec.status!=0)
      list_push_back (&thread_current ()->child_list, &exec.process_waiting_status->elem);
    else
      return TID_ERROR;
  }

  return tid;
}

/* A thread function that loads a user process and starts it
   running. */
static void
start_process (void *file_name_)
{
  struct info *file_name = file_name_;
  struct intr_frame if_;
  bool status;

  /* Initialize interrupt frame and load executable. */
  memset (&if_, 0, sizeof if_);
  if_.gs = if_.fs = if_.es = if_.ds = if_.ss = SEL_UDSEG;
  if_.cs = SEL_UCSEG;
  if_.eflags = FLAG_IF | FLAG_MBS;
  status = load (file_name->fname, &if_.eip, &if_.esp);
  int pr_ctr=PD;
  /* Allocate process_waiting_status. */
  if (status)
  {
    file_name->process_waiting_status = thread_current ()->process_waiting_status= malloc (sizeof *file_name->process_waiting_status);
    while(pr_ctr<32)
      pr_ctr++;
    status = (file_name->process_waiting_status != NULL); 
    if(!status)
      pr_ctr=pr_ctr-32;
    else
    {
      lock_init (&file_name->process_waiting_status->lock);
      lock_init (&file_name->process_waiting_status->wait_lock);
      file_name->process_waiting_status->ref_cnt = 2;
      file_name->process_waiting_status->tid = thread_current ()->tid;
      file_name->process_waiting_status->exit_code = -1;
      sema_init (&file_name->process_waiting_status->dead, 0);
      file_name->process_waiting_status->waited = false;
    }
  }
  file_name->status = status;
  sema_up (&file_name->s_load);
  if (!status) 
    thread_exit ();

  /* Start the user process by simulating a return from an
     interrupt, implemented by intr_exit (in
     threads/intr-stubs.S).  Because intr_exit takes all of its
     arguments on the stack in the form of a `struct intr_frame',
     we just point the stack pointer (%esp) to our stack frame
     and jump to it. */
  asm volatile ("movl %0, %%esp; jmp intr_exit" : : "g" (&if_) : "memory");
  NOT_REACHED ();
}


/* Waits for thread TID to die and returns its exit status.  If
   it was terminated by the kernel (i.e. killed due to an
   exception), returns -1.  If TID is invalid or if it was not a
   child of the calling process, or if process_wait() has already
   been statusfully called for the given TID, returns -1
   immediately, without waiting.
   
   This function will be implemented in problem 2-2.  For now, it
   does nothing. */

struct process_waiting_status *waiting_status(tid_t tid)
{
  struct thread *cur = thread_current();
  struct list_elem *item;

  for (item=list_begin (&cur->child_list); item!=list_end(&cur->child_list); item=list_next(item))
  {
    struct process_waiting_status *ws;
    ws = list_entry (item, struct process_waiting_status, elem);
    lock_acquire(&ws->wait_lock);
    if (ws->tid == tid && !ws->waited)
    {
      ws->waited = true;
      lock_release (&ws->wait_lock);
      return ws;
    }
    else
      lock_release (&ws->wait_lock);      
  }
  return NULL;
}

int
process_wait (tid_t child_tid) 
{ 
  struct process_waiting_status *ws = waiting_status(child_tid);
  int ret=-1;
  if(ws!=NULL)
  {
    for(;ws->dead.value == 0;)
    {
      thread_yield ();
    }
  }
  else
  {
    return ret;
  }
  return ws->exit_code;
}


/* Free the current process's resources. */
void
process_exit (void)
{
  struct thread *cur = thread_current ();
  uint32_t *pd;

  file_close (cur->bin_file);

  struct list_elem *item, *next;
  if (cur->process_waiting_status != NULL) 
  {
    int temp=0;
    struct process_waiting_status *cs = cur->process_waiting_status;
    printf ("%s: exit(%d)\n", cur->name, cur->process_waiting_status->exit_code);
    sema_up(&cur->process_waiting_status->dead);
    lock_acquire (&cs->lock);
    temp = --cs->ref_cnt;
    lock_release (&cs->lock);
    if (!temp)
      free (cs);
  }
  item = list_begin (&cur->child_list);
  while(item != list_end (&cur->child_list))
  {
    int temp=0;
    struct process_waiting_status *cs = list_entry (item, struct process_waiting_status, elem);
    next = list_remove (item);
    lock_acquire (&cs->lock);
    temp = --cs->ref_cnt;
    lock_release (&cs->lock);
    if (!temp)
      free (cs);
    item = next;
  }
  
  /* Destroy the current process's page directory and switch back
     to the kernel-only page directory. */
  pd = cur->pagedir;
  if (pd != NULL) 
    {
      /* Correct ordering here is crucial.  We must set
         cur->pagedir to NULL before switching page directories,
         so that a timer interrupt can't switch back to the
         process page directory.  We must activate the base page
         directory before destroying the process's page
         directory, or our active page directory will be one
         that's been freed (and cleared). */
      cur->pagedir = NULL;
      pagedir_activate (NULL);
      pagedir_destroy (pd);
    }
}

/* Sets up the CPU for running user code in the current
   thread.
   This function is called on every context switch. */
void
process_activate (void)
{
  struct thread *t = thread_current ();

  /* Activate thread's page tables. */
  pagedir_activate (t->pagedir);

  /* Set thread's kernel stack for use in processing
     interrupts. */
  tss_update ();
}

/* We load ELF binaries.  The following definitions are taken
   from the ELF specification, [ELF1], more-or-less verbatim.  */

/* ELF types.  See [ELF1] 1-2. */
typedef uint32_t Elf32_Word, Elf32_Addr, Elf32_Off;
typedef uint16_t Elf32_Half;

/* For use with ELF types in printf(). */
#define PE32Wx PRIx32   /* Print Elf32_Word in hexadecimal. */
#define PE32Ax PRIx32   /* Print Elf32_Addr in hexadecimal. */
#define PE32Ox PRIx32   /* Print Elf32_Off in hexadecimal. */
#define PE32Hx PRIx16   /* Print Elf32_Half in hexadecimal. */

/* Executable header.  See [ELF1] 1-4 to 1-8.
   This appears at the very beginning of an ELF binary. */
struct Elf32_Ehdr
  {
    unsigned char e_ident[16];
    Elf32_Half    e_type;
    Elf32_Half    e_machine;
    Elf32_Word    e_version;
    Elf32_Addr    e_entry;
    Elf32_Off     e_phoff;
    Elf32_Off     e_shoff;
    Elf32_Word    e_flags;
    Elf32_Half    e_ehsize;
    Elf32_Half    e_phentsize;
    Elf32_Half    e_phnum;
    Elf32_Half    e_shentsize;
    Elf32_Half    e_shnum;
    Elf32_Half    e_shstrndx;
  };

/* Program header.  See [ELF1] 2-2 to 2-4.
   There are e_phnum of these, starting at file offset e_phoff
   (see [ELF1] 1-6). */
struct Elf32_Phdr
  {
    Elf32_Word p_type;
    Elf32_Off  p_offset;
    Elf32_Addr p_vaddr;
    Elf32_Addr p_paddr;
    Elf32_Word p_filesz;
    Elf32_Word p_memsz;
    Elf32_Word p_flags;
    Elf32_Word p_align;
  };

/* Values for p_type.  See [ELF1] 2-3. */
#define PT_NULL    0            /* Ignore. */
#define PT_LOAD    1            /* Loadable segment. */
#define PT_DYNAMIC 2            /* Dynamic linking info. */
#define PT_INTERP  3            /* Name of dynamic loader. */
#define PT_NOTE    4            /* Auxiliary info. */
#define PT_SHLIB   5            /* Reserved. */
#define PT_PHDR    6            /* Program header table. */
#define PT_STACK   0x6474e551   /* Stack segment. */

/* Flags for p_flags.  See [ELF3] 2-3 and 2-4. */
#define PF_X 1          /* Executable. */
#define PF_W 2          /* Writable. */
#define PF_R 4          /* Readable. */

static bool setup_stack (const char *cmd_line, void **esp);
static bool validate_segment (const struct Elf32_Phdr *, struct file *);
static bool load_segment (struct file *file, off_t ofs, uint8_t *upage,
                          uint32_t read_bytes, uint32_t zero_bytes,
                          bool writable);

/* Loads an ELF executable from fname into the current thread.
   Stores the executable's entry point into *EIP
   and its initial stack pointer into *ESP.
   Returns true if statusful, false otherwise. */
bool load (const char *cmd_line, void (**eip) (void), void **esp) 
{
  struct thread *t = thread_current ();
  char fname[257];
  struct Elf32_Ehdr ehdr;
  struct file *file = NULL;
  off_t file_ofs;
  bool status = false;
  int i;
  t->pagedir = pagedir_create ();
  if (t->pagedir == NULL) 
    goto done;
  process_activate ();
  for (;*cmd_line == ' ';)
    cmd_line++;
  size_t n=sizeof(fname);
  strlcpy (fname, cmd_line, n);
  char *cp;
  cp = strchr (fname, ' ');
  if (cp != NULL)
    *cp = '\0';
  file = filesys_open (fname);
  t->bin_file = file;
  if (file == NULL) 
    {
      printf ("load: %s: open failed\n", fname);
      goto done; 
    }
  file_deny_write (file);

  /* Read and verify executable header. */
  if (file_read (file, &ehdr, sizeof ehdr) != sizeof ehdr
      || memcmp (ehdr.e_ident, "\177ELF\1\1\1", 7)
      || ehdr.e_type != 2
      || ehdr.e_machine != 3
      || ehdr.e_version != 1
      || ehdr.e_phentsize != sizeof (struct Elf32_Phdr)
      || ehdr.e_phnum > 1024) 
    {
      printf ("load: %s: error loading executable\n", fname);
      goto done; 
    }

  /* Read program headers. */
  file_ofs = ehdr.e_phoff;
  for (i = 0; i < ehdr.e_phnum; i++) 
    {
      struct Elf32_Phdr phdr;

      if (file_ofs < 0 || file_ofs > file_length (file))
        goto done;
      file_seek (file, file_ofs);

      if (file_read (file, &phdr, sizeof phdr) != sizeof phdr)
        goto done;
      file_ofs += sizeof phdr;
      switch (phdr.p_type) 
        {
        case PT_NULL:
        case PT_NOTE:
        case PT_PHDR:
        case PT_STACK:
        default:
          /* Ignore this segment. */
          break;
        case PT_DYNAMIC:
        case PT_INTERP:
        case PT_SHLIB:
          goto done;
        case PT_LOAD:
          if (validate_segment (&phdr, file)) 
            {
              bool writable = (phdr.p_flags & PF_W) != 0;
              uint32_t file_page = phdr.p_offset & ~PGMASK;
              uint32_t mem_page = phdr.p_vaddr & ~PGMASK;
              uint32_t page_offset = phdr.p_vaddr & PGMASK;
              uint32_t read_bytes, zero_bytes;
              if (phdr.p_filesz > 0)
                {
                  /* Normal segment.
                     Read initial part from disk and zero the rest. */
                  read_bytes = page_offset + phdr.p_filesz;
                  zero_bytes = (ROUND_UP (page_offset + phdr.p_memsz, PGSIZE)
                                - read_bytes);
                }
              else 
                {
                  /* Entirely zero.
                     Don't read anything from disk. */
                  read_bytes = 0;
                  zero_bytes = ROUND_UP (page_offset + phdr.p_memsz, PGSIZE);
                }
              if (!load_segment (file, file_page, (void *) mem_page,
                                 read_bytes, zero_bytes, writable))
                goto done;
            }
          else
            goto done;
          break;
        }
    }

  /* Set up stack. */
  if (!setup_stack (cmd_line, esp))
    goto done;

  /* Start address. */
  *eip = (void (*) (void)) ehdr.e_entry;

  status = true;

 done:
  /* We arrive here whether the load is statusful or not. */
  return status;
}

/* load() helpers. */

static bool install_page (void *upage, void *kpage, bool writable);

/* Checks whether PHDR describes a valid, loadable segment in
   FILE and returns true if so, false otherwise. */
static bool
validate_segment (const struct Elf32_Phdr *phdr, struct file *file) 
{
  /* p_offset and p_vaddr must have the same page offset. */
  if ((phdr->p_offset & PGMASK) != (phdr->p_vaddr & PGMASK)) 
    return false; 

  /* p_offset must point within FILE. */
  if (phdr->p_offset > (Elf32_Off) file_length (file)) 
    return false;

  /* p_memsz must be at least as big as p_filesz. */
  if (phdr->p_memsz < phdr->p_filesz) 
    return false; 

  /* The segment must not be empty. */
  if (phdr->p_memsz == 0)
    return false;
  
  /* The virtual memory region must both start and end within the
     user address space range. */
  if (!is_user_vaddr ((void *) phdr->p_vaddr))
    return false;
  if (!is_user_vaddr ((void *) (phdr->p_vaddr + phdr->p_memsz)))
    return false;

  /* The region cannot "wrap around" across the kernel virtual
     address space. */
  if (phdr->p_vaddr + phdr->p_memsz < phdr->p_vaddr)
    return false;

  /* Disallow mapping page 0.
     Not only is it a bad idea to map page 0, but if we allowed
     it then user code that passed a null pointer to system calls
     could quite likely panic the kernel by way of null pointer
     assertions in memcpy(), etc. */
  if (phdr->p_vaddr < PGSIZE)
    return false;

  /* It's okay. */
  return true;
}

/* Loads a segment starting at offset OFS in FILE at address
   UPAGE.  In total, READ_BYTES + ZERO_BYTES bytes of virtual
   memory are initialized, as follows:

        - READ_BYTES bytes at UPAGE must be read from FILE
          starting at offset OFS.

        - ZERO_BYTES bytes at UPAGE + READ_BYTES must be zeroed.

   The pages initialized by this function must be writable by the
   user process if WRITABLE is true, read-only otherwise.

   Return true if statusful, false if a memory allocation error
   or disk read error occurs. */
static bool
load_segment (struct file *file, off_t ofs, uint8_t *upage,
              uint32_t read_bytes, uint32_t zero_bytes, bool writable) 
{
  ASSERT ((read_bytes + zero_bytes) % PGSIZE == 0);
  ASSERT (pg_ofs (upage) == 0);
  ASSERT (ofs % PGSIZE == 0);

  file_seek (file, ofs);
  while (read_bytes > 0 || zero_bytes > 0) 
    {
      /* Calculate how to fill this page.
         We will read PAGE_READ_BYTES bytes from FILE
         and zero the final PAGE_ZERO_BYTES bytes. */
      size_t page_read_bytes = read_bytes < PGSIZE ? read_bytes : PGSIZE;
      size_t page_zero_bytes = PGSIZE - page_read_bytes;

      /* Get a page of memory. */
      uint8_t *kpage = palloc_get_page (PAL_USER);
      if (kpage == NULL)
        return false;

      /* Load this page. */
      if (file_read (file, kpage, page_read_bytes) != (int) page_read_bytes)
        {
          palloc_free_page (kpage);
          return false; 
        }
      memset (kpage + page_read_bytes, 0, page_zero_bytes);

      /* Add the page to the process's address space. */
      if (!install_page (upage, kpage, writable)) 
        {
          palloc_free_page (kpage);
          return false; 
        }

      /* Advance. */
      read_bytes -= page_read_bytes;
      zero_bytes -= page_zero_bytes;
      upage += PGSIZE;
    }
  return true;
}

static void reverse_stack (int argc, char **argv) 
{
   while (argc>1)
   {
      char *tmp = argv[0];
      argv[0] = argv[--argc];
      argv[argc] = tmp;
      ++argv;
      argc -=1;
   }
}

static void *push_stack (uint8_t *kpage, size_t *ofs, const void *buffer, size_t s) 
{
  size_t p_size = ROUND_UP (s, sizeof (uint32_t));
  if (*ofs >= p_size)
  {
    *ofs = *ofs - p_size;
    memcpy (kpage + *ofs + (p_size - s), buffer, s);
    return kpage + *ofs + (p_size - s);
  }
  else{
    return NULL;
  }
}

static bool cmd_func (uint8_t *kpage, uint8_t *upage, const char *cmd_line,void **esp)
{
  size_t ofs = PGSIZE;
  char *const null = NULL;
  char *cmd_line_copy;
  char *karg, *saveptr;
  int argc;
  char **argv;
  int n=strlen (cmd_line) + 1;
  cmd_line_copy = push_stack (kpage, &ofs, cmd_line, n);
  void *temp=push_stack (kpage, &ofs, &null, sizeof null);
  if (cmd_line_copy == NULL || temp == NULL)
    return false;

  argc = 0;
  karg = strtok_r (cmd_line_copy, " ", &saveptr);
  while ( karg != NULL)
  {
    void *uarg = upage + (karg - (char *) kpage);
    void *tmp=push_stack (kpage, &ofs, &uarg, sizeof uarg);
    if (tmp == NULL)
      return false;
    ++argc;
    karg = strtok_r (NULL, " ", &saveptr);
  }

  argv = (char **) (upage + ofs);
  reverse_stack (argc, (char **) (kpage + ofs));

  if (push_stack (kpage, &ofs, &argv, sizeof argv) != NULL && push_stack (kpage, &ofs, &argc, sizeof argc) != NULL && push_stack (kpage, &ofs, &null, sizeof null) != NULL)
  {  
    *esp = upage + ofs;
    return true;
  }
  else
  {
    return false;
  }
}

/* Create a minimal stack by mapping a page at the
   top of user virtual memory.  Fill in the page using CMD_LINE
   and sets *ESP to the stack pointer. */
static bool
setup_stack (const char *cmd_line, void **esp) 
{
  uint8_t *kpage;
  bool status = false;

  kpage = palloc_get_page (PAL_USER | PAL_ZERO);
  if (kpage != NULL) 
    {
      uint8_t *upage = ((uint8_t *) PHYS_BASE) - PGSIZE;
      status = install_page (upage, kpage, true);
      if (status==true)
      {
        status = cmd_func (kpage, upage, cmd_line, esp);
      }
      else
        palloc_free_page (kpage);
    }
  return status;
}

/* Adds a mapping from user virtual address UPAGE to kernel
   virtual address KPAGE to the page table.
   If WRITABLE is true, the user process may modify the page;
   otherwise, it is read-only.
   UPAGE must not already be mapped.
   KPAGE should probably be a page obtained from the user pool
   with palloc_get_page().
   Returns true on status, false if UPAGE is already mapped or
   if memory allocation fails. */
static bool
install_page (void *upage, void *kpage, bool writable)
{
  struct thread *t = thread_current ();

  /* Verify that there's not already a page at that virtual
     address, then map our page there. */
  return (pagedir_get_page (t->pagedir, upage) == NULL
          && pagedir_set_page (t->pagedir, upage, kpage, writable));
}