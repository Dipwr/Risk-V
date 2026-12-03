RiskOS v0.1 - Phase 2 RV32IM Microkernel OS
============================================
Built-in Shell Commands:
  ls [path]        List directory contents
  cd <path>        Change working directory
  pwd              Print current directory
  cat <file>       Print file contents
  echo ...         Print text (supports > and >>)
  touch <file>     Create empty file
  mkdir <dir>      Create directory
  rm <path>        Remove file or empty directory
  cp <src> <dst>   Copy file
  mv <src> <dst>   Move/rename file
  hexdump <file>   Hex + ASCII dump
  stat <path>      Show inode info
  df / free        Show ramfs & memory usage
  uptime           Show system uptime
  clear            Clear screen
  edit <file>      Full-screen text editor (^S save, ^Q quit)
  rx <path>        Receive file over UART (tools/send_file.py)
  reboot           Soft reset SoC

Native Apps (/bin):
  hello [args...]  Userland ECALL demo
  wc <file>        Count lines, words, bytes
  grep <pat> <f>   Search lines in file
  sysinfo          System & CSR counters
  crash <mode>     Test trap/Ctrl+C recovery (ill|align|loop)
  gol              Conway's Game of Life (r=reset, q=quit)
