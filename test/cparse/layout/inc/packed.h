/* Included by the packed_* cases. */
struct plain { char c; int i; short s; long long ll; };
struct __attribute__((packed)) packed { char c; int i; short s; long long ll; };
struct packed_after { char c; int i; short s; long long ll; } __attribute__((packed));
struct packed_field { char c; int i __attribute__((packed)); short s; long long ll; };
struct aligned_struct { char c; } __attribute__((aligned(8)));
struct aligned_field { char c; int i __attribute__((aligned(8))); char d; };
struct packed_aligned { char c; int i; } __attribute__((packed, aligned(2)));
struct packed_bits { char c; unsigned long a : 20; unsigned long b : 20; char d; } __attribute__((packed));
struct packed_holds_plain { char c; struct plain p; } __attribute__((packed));
struct holds_packed { char c; struct packed p; int i; };
typedef int int_a8 __attribute__((aligned(8)));
struct with_aligned_typedef { char c; int_a8 i; char d; };
#pragma pack(push, 1)
struct pack1 { char c; int i; short s; long long ll; };
#pragma pack(push, 2)
struct pack2 { char c; int i; short s; long long ll; };
struct pack2_bits { char c; unsigned long a : 20; unsigned long b : 20; };
#pragma pack(pop)
struct pack1_again { char c; long long ll; };
#pragma pack(pop)
struct unpacked_again { char c; long long ll; };
#pragma pack(4)
struct pack4 { char c; long long ll; short s; };
#pragma pack()
struct pack_reset { char c; long long ll; };
struct alignas_field { char c; _Alignas(8) char d; char e; };
