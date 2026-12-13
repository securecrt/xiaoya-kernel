/* crypt() for the rescue dropbear: SHA-512 crypt ($6$) only.
 *
 * The cross toolchain's glibc ships no libcrypt, so a dropbear
 * built with password auth has nothing to link crypt() against.
 * This is a small, self-contained implementation of the standard
 * $6$ algorithm (Drepper, "Unix crypt using SHA-256/512"), using
 * the SHA-512 already bundled with dropbear (libtomcrypt). It is
 * linked as a private libcrypt.a by build-dropbear.sh; nothing
 * else uses it. Unsupported settings return NULL, which dropbear
 * treats as a locked account.
 *
 * Verified against the host libcrypt:
 *   crypt("Hello world!", "$6$saltstring$")
 *   = $6$saltstring$svn8UoSVapNtMuq1ukKS4tPQd8iKwSMHWjl/
 *     O817G3uBnIFNjnQJuesI68u4OTLiBFdcbYEdFCoEOfaS35inz1
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

/* libtomcrypt SHA-512, declared opaquely so this file needs no
 * dropbear/tomcrypt headers; the state struct is well under
 * 512 bytes. Linked from dropbear's bundled libtomcrypt.a. */
typedef struct { unsigned long long opaque[64]; } sha512_state;
int sha512_init(sha512_state *md);
int sha512_process(sha512_state *md, const unsigned char *in,
		   unsigned long inlen);
int sha512_done(sha512_state *md, unsigned char *hash);

#define SALT_MAX 16
#define ROUNDS_DEFAULT 5000
#define ROUNDS_MIN 1000
#define ROUNDS_MAX 999999999L

static const char b64[] =
	"./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";

/* Append n bytes from src, repeating it as needed. */
static void process_repeated(sha512_state *h, const unsigned char *src,
			     size_t srclen, size_t n)
{
	while (n > srclen) {
		sha512_process(h, src, srclen);
		n -= srclen;
	}
	sha512_process(h, src, n);
}

static char *encode(char *p, unsigned long w, int n)
{
	while (n-- > 0) {
		*p++ = b64[w & 0x3f];
		w >>= 6;
	}
	return p;
}

char *crypt(const char *password, const char *setting)
{
	static char out[192];
	char salt[SALT_MAX + 1];
	size_t saltlen, pwlen, i;
	long rounds = ROUNDS_DEFAULT;
	int rounds_given = 0;
	const char *s;
	unsigned char digest_a[64], digest_b[64], digest_c[64];
	unsigned char p_bytes[64], s_bytes[64];
	unsigned char *p_seq, *s_seq;
	sha512_state h;
	char *p;

	if (!password || !setting)
		return NULL;
	if (setting[0] != '$' || setting[1] != '6' || setting[2] != '$')
		return NULL;
	s = setting + 3;
	if (strncmp(s, "rounds=", 7) == 0) {
		char *end;
		rounds = strtol(s + 7, &end, 10);
		if (end == s + 7 || *end != '$')
			return NULL;
		rounds_given = 1;
		if (rounds < ROUNDS_MIN) rounds = ROUNDS_MIN;
		if (rounds > ROUNDS_MAX) rounds = ROUNDS_MAX;
		s = end + 1;
	}
	saltlen = strcspn(s, "$");
	if (saltlen > SALT_MAX) saltlen = SALT_MAX;
	memcpy(salt, s, saltlen);
	salt[saltlen] = '\0';
	pwlen = strlen(password);

	/* B = SHA512(password + salt + password) */
	sha512_init(&h);
	sha512_process(&h, (const unsigned char *)password, pwlen);
	sha512_process(&h, (const unsigned char *)salt, saltlen);
	sha512_process(&h, (const unsigned char *)password, pwlen);
	sha512_done(&h, digest_b);

	/* A = SHA512(password + salt + B[pwlen] + bits of pwlen) */
	sha512_init(&h);
	sha512_process(&h, (const unsigned char *)password, pwlen);
	sha512_process(&h, (const unsigned char *)salt, saltlen);
	process_repeated(&h, digest_b, 64, pwlen);
	for (i = pwlen; i > 0; i >>= 1) {
		if (i & 1)
			sha512_process(&h, digest_b, 64);
		else
			sha512_process(&h, (const unsigned char *)password,
				       pwlen);
	}
	sha512_done(&h, digest_a);

	/* P sequence: SHA512(password repeated pwlen times), tiled */
	sha512_init(&h);
	for (i = 0; i < pwlen; i++)
		sha512_process(&h, (const unsigned char *)password, pwlen);
	sha512_done(&h, p_bytes);
	p_seq = malloc(pwlen ? pwlen : 1);
	s_seq = malloc(saltlen ? saltlen : 1);
	if (!p_seq || !s_seq) {
		free(p_seq); free(s_seq);
		return NULL;
	}
	for (i = 0; i < pwlen; i++)
		p_seq[i] = p_bytes[i % 64];

	/* S sequence: SHA512(salt repeated 16 + A[0] times), tiled */
	sha512_init(&h);
	for (i = 0; i < 16u + digest_a[0]; i++)
		sha512_process(&h, (const unsigned char *)salt, saltlen);
	sha512_done(&h, s_bytes);
	for (i = 0; i < saltlen; i++)
		s_seq[i] = s_bytes[i % 64];

	/* Main rounds */
	memcpy(digest_c, digest_a, 64);
	for (i = 0; i < (size_t)rounds; i++) {
		sha512_init(&h);
		if (i & 1)
			sha512_process(&h, p_seq, pwlen);
		else
			sha512_process(&h, digest_c, 64);
		if (i % 3)
			sha512_process(&h, s_seq, saltlen);
		if (i % 7)
			sha512_process(&h, p_seq, pwlen);
		if (i & 1)
			sha512_process(&h, digest_c, 64);
		else
			sha512_process(&h, p_seq, pwlen);
		sha512_done(&h, digest_c);
	}
	free(p_seq);
	free(s_seq);

	/* Output: $6$[rounds=N$]salt$86-char custom base64 */
	p = out;
	p += sprintf(p, "$6$");
	if (rounds_given)
		p += sprintf(p, "rounds=%ld$", rounds);
	p += sprintf(p, "%s$", salt);
	{
		static const unsigned char order[21][3] = {
			{0,21,42},{22,43,1},{44,2,23},{3,24,45},
			{25,46,4},{47,5,26},{6,27,48},{28,49,7},
			{50,8,29},{9,30,51},{31,52,10},{53,11,32},
			{12,33,54},{34,55,13},{56,14,35},{15,36,57},
			{37,58,16},{59,17,38},{18,39,60},{40,61,19},
			{62,20,41}
		};
		int k;
		for (k = 0; k < 21; k++) {
			unsigned long w =
				((unsigned long)digest_c[order[k][0]] << 16) |
				((unsigned long)digest_c[order[k][1]] << 8) |
				digest_c[order[k][2]];
			p = encode(p, w, 4);
		}
		p = encode(p, digest_c[63], 2);
	}
	*p = '\0';
	return out;
}
