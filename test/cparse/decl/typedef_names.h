// mote: cparse
// A typedef name is an ordinary identifier where a declarator is
// expected (C11 6.7.8p3 with 6.2.3): as a member, a parameter, a tag.
typedef int value;
typedef struct value value_s;
struct value { value value; };
struct other { value_s value; int size; };
void take(value value);
void take2(value, value_s *value_s);
typedef unsigned size;
void sized(size size);
struct size { size size; };
enum size_e { size_e };
value identity(value v);
extern value (*indirect)(value);
extern value array[sizeof(value)];
