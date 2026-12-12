// wifi-ps: get/set cfg80211 power save via nl80211 generic netlink.
// Usage: wifi-ps <iface> [on|off]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <net/if.h>
#include <sys/socket.h>
#include <linux/netlink.h>
#include <linux/genetlink.h>
#include <linux/nl80211.h>

#ifndef NLA_OK
#define NLA_OK(a, len) ((len) >= (int)sizeof(struct nlattr) && \
    (a)->nla_len >= sizeof(struct nlattr) && (a)->nla_len <= (len))
#define NLA_NEXT(a, len) ((len) -= NLA_ALIGN((a)->nla_len), \
    (struct nlattr *)((char *)(a) + NLA_ALIGN((a)->nla_len)))
#define NLA_DATA(a) ((void *)((char *)(a) + NLA_HDRLEN))
#define NLA_PAYLOAD(a) ((int)((a)->nla_len) - NLA_HDRLEN)
#endif

static int seq = 1;

static int send_msg(int fd, int family, int cmd, int flags,
                    const void *attrs, int attrs_len)
{
    char buf[1024];
    struct nlmsghdr *nlh = (void *)buf;
    struct genlmsghdr *genl = NLMSG_DATA(nlh);
    int total = NLMSG_LENGTH(GENL_HDRLEN) + attrs_len;
    memset(buf, 0, sizeof(buf));
    nlh->nlmsg_len = total;
    nlh->nlmsg_type = family;
    nlh->nlmsg_flags = NLM_F_REQUEST | flags;
    nlh->nlmsg_seq = seq++;
    genl->cmd = cmd;
    genl->version = 1;
    if (attrs_len)
        memcpy((char *)genl + GENL_HDRLEN, attrs, attrs_len);
    struct sockaddr_nl sa = { .nl_family = AF_NETLINK };
    return sendto(fd, buf, total, 0, (struct sockaddr *)&sa, sizeof(sa));
}

static int add_attr(char *buf, int *len, int type, const void *data, int dlen)
{
    struct nlattr *a = (void *)(buf + *len);
    a->nla_type = type;
    a->nla_len = NLA_HDRLEN + dlen;
    memcpy((char *)a + NLA_HDRLEN, data, dlen);
    *len += NLA_ALIGN(a->nla_len);
    return 0;
}

// Receive one reply; if want_attr >=0, copy its u32 value to *out.
// Returns 0 on ACK/data, negative errno on NLMSG_ERROR.
static int recv_reply(int fd, int want_attr, unsigned int *out)
{
    char buf[8192];
    for (;;) {
        int n = recv(fd, buf, sizeof(buf), 0);
        if (n < 0)
            return -errno;
        for (struct nlmsghdr *nlh = (void *)buf; NLMSG_OK(nlh, n);
             nlh = NLMSG_NEXT(nlh, n)) {
            if (nlh->nlmsg_type == NLMSG_ERROR) {
                struct nlmsgerr *e = NLMSG_DATA(nlh);
                return e->error; // 0 = ACK, <0 = error
            }
            if (nlh->nlmsg_type == NLMSG_DONE)
                return 0;
            struct genlmsghdr *genl = NLMSG_DATA(nlh);
            int alen = nlh->nlmsg_len - NLMSG_LENGTH(GENL_HDRLEN);
            struct nlattr *a = (void *)((char *)genl + GENL_HDRLEN);
            for (; NLA_OK(a, alen); a = NLA_NEXT(a, alen)) {
                if (a->nla_type == want_attr && out) {
                    if (NLA_PAYLOAD(a) >= 4)
                        *out = *(unsigned int *)NLA_DATA(a);
                    else if (NLA_PAYLOAD(a) >= 2)
                        *out = *(unsigned short *)NLA_DATA(a);
                }
            }
            return 0;
        }
    }
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <iface> [on|off]\n", argv[0]);
        return 2;
    }
    unsigned int ifindex = if_nametoindex(argv[1]);
    if (!ifindex) {
        perror("if_nametoindex");
        return 1;
    }
    int fd = socket(AF_NETLINK, SOCK_RAW, NETLINK_GENERIC);
    if (fd < 0) {
        perror("socket");
        return 1;
    }
    struct timeval tv = { .tv_sec = 5 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    // Resolve nl80211 family id via genl ctrl.
    char attrs[256];
    int alen = 0;
    add_attr(attrs, &alen, CTRL_ATTR_FAMILY_NAME, "nl80211", 8);
    if (send_msg(fd, GENL_ID_CTRL, CTRL_CMD_GETFAMILY, 0, attrs, alen) < 0) {
        perror("send ctrl");
        return 1;
    }
    unsigned int family = 0;
    int rc = recv_reply(fd, CTRL_ATTR_FAMILY_ID, &family);
    if (rc < 0 || !family) {
        fprintf(stderr, "genl ctrl failed rc=%d family=%u\n", rc, family);
        return 1;
    }

    if (argc >= 3) {
        unsigned int ps;
        if (!strcmp(argv[2], "off"))
            ps = NL80211_PS_DISABLED;
        else if (!strcmp(argv[2], "on"))
            ps = NL80211_PS_ENABLED;
        else {
            fprintf(stderr, "expected on|off\n");
            return 2;
        }
        alen = 0;
        add_attr(attrs, &alen, NL80211_ATTR_IFINDEX, &ifindex, 4);
        add_attr(attrs, &alen, NL80211_ATTR_PS_STATE, &ps, 4);
        if (send_msg(fd, family, NL80211_CMD_SET_POWER_SAVE,
                     NLM_F_ACK, attrs, alen) < 0) {
            perror("send set");
            return 1;
        }
        rc = recv_reply(fd, -1, NULL);
        if (rc < 0) {
            fprintf(stderr, "SET_POWER_SAVE failed: %s\n", strerror(-rc));
            return 1;
        }
        printf("set power_save=%s ok\n", argv[2]);
    }

    alen = 0;
    add_attr(attrs, &alen, NL80211_ATTR_IFINDEX, &ifindex, 4);
    if (send_msg(fd, family, NL80211_CMD_GET_POWER_SAVE, 0, attrs, alen) < 0) {
        perror("send get");
        return 1;
    }
    unsigned int ps = 0xffffffff;
    rc = recv_reply(fd, NL80211_ATTR_PS_STATE, &ps);
    if (rc < 0) {
        fprintf(stderr, "GET_POWER_SAVE failed: %s\n", strerror(-rc));
        return 1;
    }
    printf("power_save: %s (%u)\n",
           ps == NL80211_PS_ENABLED ? "on" :
           ps == NL80211_PS_DISABLED ? "off" : "unknown", ps);
    return 0;
}
