/* The program that packaging/check.py runs and debugs. Made from it with hackcc, in
 * packaging/check:  hack-cc -O0 src/prog.c -o prog.hack */
int total;
unsigned long big = 4000000000UL;
long long wide = -5000000000LL;

static int square(int x)
{
	return x * x;
}

int main(void)
{
	int i;

	for (i = 1; i <= 5; i++)
		total += square(i);
	*(int *)16384 = total;
	return total;
}
