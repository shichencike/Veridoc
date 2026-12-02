/* fwcfg.c - QEMU fw_cfg：按目录项读取宿主机文件
 *
 * 0x510 是 16 位选择器（写 key），0x511 是 8 位数据串口。
 * 注意：曾经用 inw(0x510) 轮询"数据就绪位"，在 SeaBIOS 交接后的保护模式里
 * 永远读到 0，于是整个加载器卡死在第一次读之前——后来改成纯 inb 顺序读，
 * 不再依赖那个状态位：QEMU 的 fw_cfg 在 outw 之后数据就已就绪。
 */

typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32;

static void outw(u16 p,u16 v){__asm__ volatile("outw %0,%1"::"a"(v),"Nd"(p));}
static void outb(u16 p,u8 v){__asm__ volatile("outb %0,%1"::"a"(v),"Nd"(p));}
static u8 inb(u16 p){u8 v;__asm__ volatile("inb %1,%0":"=a"(v):"Nd"(p));return v;}
static void putc_(char c){while((inb(0x3FD)&0x20)==0){}outb(0x3F8,(u8)c);}


/* 串口输出：0x3F8 是 COM1，0x3FD 的 bit5 为"发送保持寄存器空" */
void putc_serial(char c){ while ((inb(0x3FD) & 0x20) == 0) { } outb(0x3F8,(u8)c); }
void print(const char *s){ while (*s) putc_serial(*s++); }
void print_u(u32 v){ char b[16]; int i=0; if(!v){putc_serial('0');return;} while(v){b[i++]=(char)('0'+v%10);v/=10;} while(i) putc_serial(b[--i]); }
void print_hex(u32 v,int digits){ const char*h="0123456789abcdef"; print("0x"); for(int i=digits-1;i>=0;--i) putc_serial(h[(v>>(i*4))&0xF]); }

void fw_select(u16 key){ outw(0x510,key); }
void fw_read(u8 *buf, u32 len){
    for (u32 i=0;i<len;++i) buf[i] = inb(0x511);
}
static u32 be16(const u8*p){ return ((u32)p[0]<<8)|p[1]; }
static u32 be32(const u8*p){ return ((u32)p[0]<<24)|((u32)p[1]<<16)|((u32)p[2]<<8)|p[3]; }

u32 fw_find(const char *name, u32 *out_size){
    fw_select(0x0019);
    u8 r[4]; fw_read(r,4);
    u32 n = be32(r);
    for (u32 i=0;i<n;++i){
        u8 e[64]; fw_read(e,64);
        const char *nm = (const char*)(e+8);
        int k=0; while(nm[k]&&name[k]&&nm[k]==name[k]) ++k;
        if (nm[k]==0 && name[k]==0){
            /* FW_CFG_DIR_ENTRY: u32 size; u16 select; u16 reserved; char name[56];
               所以 size 在 e+0，select 在 e+4，名字在 e+8。 */
            if (out_size) *out_size = be32(e+0);
            return be16(e+4);
        }
    }
    return 0;
}

/* 只判断条目在不在，不读内容 */
int fw_present(const char *name)
{
    u32 size = 0;
    return fw_find(name, &size) != 0;
}

u32 fw_load(const char *name, u8 *dst, u32 cap){
    u32 size=0;
    u32 sel = fw_find(name,&size);
    if (!sel) { print("[fw] 找不到 "); print(name); print("\n"); return 0; }
    print("[fw] "); print(name); print(" size="); print_u(size); print(" sel="); print_u(sel); print("\n");
    if (size > cap) return 0;
    fw_select((u16)sel);
    fw_read(dst,size);
    return size;
}
