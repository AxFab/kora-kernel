#include <kernel/vfs.h>
#include <kernel/errno.h>

typedef struct pelmt pelmt_t;

struct path {
    llhead_t list;
    fnode_t *node;
    bool directory; // Ends by a slash
};

struct pelmt {
    llnode_t node;
    char name[1];
};


static fnode_t *vfs_release_path(path_t *path, bool keep_node)
{
    int err = errno; // kfree() clears it
    fnode_t *node = path->node;
    pelmt_t *el;
    for (;;) {
        el = itemof(ll_pop_front(&path->list), pelmt_t, node);
        if (el == NULL)
            break;
        kfree(el);
    }
    if (path->node && !keep_node) {
        vfs_close_fnode(path->node);
        node = NULL;
    }
    kfree(path);
    errno = err;
    return node;
}

/* Cut a path into its names, a slash at the end asks for a directory */
static int vfs_split(const char *str, llhead_t *list, bool *directory)
{
    for (;;) {
        while (*str == '/')
            str++;
        if (*str == '\0') {
            *directory = true; // Only for those with a slash at the end
            return 0;
        }

        int s = 0;
        while (str[s] != '/' && str[s] != '\0')
            s++;
        if (s >= 256) {
            errno = ENAMETOOLONG;
            return -1;
        }

        if (s != 1 || str[0] != '.') {
            pelmt_t *el = kalloc(sizeof(pelmt_t) + s + 1);
            memcpy(el->name, str, s);
            el->name[s] = '\0';
            ll_push_back(list, &el->node);
        } else
            *directory = true;
        str += s;
        if (*str == '\0')
            return 0;
        *directory = false;
    }
}

static path_t *vfs_breakup_path(fs_anchor_t *fsanchor, const char *str)
{
    path_t *path = kalloc(sizeof(path_t));
    splock_lock(&fsanchor->lock);
    path->node = vfs_open_fnode(*str == '/' ? fsanchor->root : fsanchor->pwd);
    splock_unlock(&fsanchor->lock);
    if (vfs_split(str, &path->list, &path->directory) != 0) {
        vfs_release_path(path, false);
        return NULL;
    }
    return path;
}

/* Replace the link by its target: its names come before those left on the path */
static int vfs_follow(fs_anchor_t *fsanchor, path_t *path, inode_t *ino, int *links)
{
    if ((*links)++ > 25) {
        errno = ELOOP;
        return -1;
    }

    char *target = kalloc(PAGE_SIZE);
    if (vfs_readsymlink(ino, target, PAGE_SIZE) < 0) {
        kfree(target);
        errno = EIO;
        return -1;
    }

    target[PAGE_SIZE - 1] = '\0';
    bool absolute = *target == '/';
    bool empty = *target == '\0';
    bool last = path->list.count_ == 0;
    bool directory = false;
    llhead_t names = INIT_LLHEAD;
    int ret = empty ? 0 : vfs_split(target, &names, &directory);
    kfree(target);
    while (names.count_ > 0) {
        pelmt_t *el = itemof(ll_pop_back(&names), pelmt_t, node);
        if (ret == 0)
            ll_push_front(&path->list, &el->node);
        else
            kfree(el);
    }
    if (empty)
        errno = ENOENT;
    if (ret != 0 || empty)
        return -1;
    if (last && directory)
        path->directory = true;

    fnode_t *node = path->node;
    if (absolute) {
        splock_lock(&fsanchor->lock);
        path->node = vfs_open_fnode(fsanchor->root);
        splock_unlock(&fsanchor->lock);
    } else
        path->node = vfs_parentof(node);
    vfs_close_fnode(node);
    return 0;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

const char *ftype_char = "?rbpcnslfd";

char *vfs_inokey(inode_t *ino, char *buf)
{
    if (ino == NULL)
        snprintf(buf, 16, "..-....-?");
    else
       snprintf(buf, 16, "%02d-%04d-%c", ino->dev->no, ino->no, ftype_char[ino->type]);
    return buf;
}
EXPORT_SYMBOL(vfs_inokey, 0);

int vfs_lookup(fnode_t *node);

/* Go one step further on the path */
static int vfs_walk(fs_anchor_t *fsanchor, path_t *path, user_t *user, int *links)
{
    if (vfs_lookup(path->node) != 0)
        return -1;
    inode_t *ino = vfs_inodeof(path->node);
    if (ino == NULL)
        return -1;

    int ret = -1;
    if (ino->type == FL_LNK) {
        ret = vfs_follow(fsanchor, path, ino, links);
        vfs_close_inode(ino);
        return ret;
    }

    fnode_t *node = path->node;
    if (ino->type != FL_DIR)
        errno = ENOTDIR;
    else if (vfs_access(ino, user, VM_EX) != 0)
        errno = EACCES;
    else {
        ret = 0;
        pelmt_t *el = itemof(ll_pop_front(&path->list), pelmt_t, node);
        if (strcmp(el->name, "..") != 0)
            path->node = vfs_fsnode_from(node, el->name);
        else if (node != fsanchor->root && node->parent != NULL)
            path->node = vfs_parentof(node);
        else
            path->node = vfs_open_fnode(node); // The root is its own parent
        kfree(el);
        vfs_close_fnode(node);
    }
    vfs_close_inode(ino);
    return ret;
}

/* Find the node of a path. If it has to be resolved, the file must exist.
 * With `follow` a link is replaced by its target, even when that one is missing
 * and doesn't have to be resolved. */
fnode_t *vfs_search(fs_anchor_t *fsanchor, const char *pathname, user_t *user, bool resolve, bool follow)
{
    assert(can_sleep());
    if (pathname[0] == '\0') {
        errno = ENOENT; // Not the working directory, that's `.`
        return NULL;
    }
    path_t *path = vfs_breakup_path(fsanchor, pathname);
    if (path == NULL)
        return NULL;

    int links = 0;
    for (;;) {
        while (path->list.count_ > 0) {
            if (vfs_walk(fsanchor, path, user, &links) != 0)
                return vfs_release_path(path, false);
        }

        if (!resolve && !follow)
            return vfs_release_path(path, true);

        inode_t *ino = vfs_lookup(path->node) == 0 ? vfs_inodeof(path->node) : NULL;
        if (ino == NULL) {
            if (!resolve)
                errno = 0;
            return vfs_release_path(path, !resolve);
        }
        bool link = ino->type == FL_LNK && (follow || path->directory);
        int ret = link ? vfs_follow(fsanchor, path, ino, &links) : 0;
        if (!link && path->directory && ino->type != FL_DIR) {
            errno = ENOTDIR;
            ret = -1;
        }
        vfs_close_inode(ino);
        if (ret != 0)
            return vfs_release_path(path, false);
        if (!link)
            return vfs_release_path(path, true);
    }
}

inode_t *vfs_search_ino(fs_anchor_t *fsanchor, const char *pathname, user_t *user, bool follow)
{
    fnode_t *node = vfs_search(fsanchor, pathname, user, true, follow);
    if (node == NULL)
        return NULL;
    inode_t *ino = vfs_inodeof(node);
    vfs_close_fnode(node);
    return ino;
}
