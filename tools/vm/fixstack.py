import re
# entry32.S: 栈放进 .stack 段，并放到 1MB 之后紧邻的位置（不写进 .bss 尾部）
p='entry32.S'; s=open(p).read()
s=s.replace('''    .section .bss
    .align 16
stack:      .skip 65536
stack_top:''','''    .section .stack,"aw",@nobits
    .align 16
stack:      .skip 65536
stack_top:''')
open(p,'w').write(s)

p='entry64.S'; s=open(p).read()
s=s.replace('''    .section .bss
    .align 16
stack64:  .skip 65536''','''    .section .stack,"aw",@nobits
    .align 16
stack64:  .skip 65536''')
open(p,'w').write(s)
print("ok")
