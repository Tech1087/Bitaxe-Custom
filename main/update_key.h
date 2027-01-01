#ifndef UPDATE_KEY_H_
#define UPDATE_KEY_H_

/* Public half of the key that signs releases: an uncompressed P-256 point, 130 hex digits.
 * The publish script fills this in. While it is empty, this build cannot install updates
 * from GitHub, because it has no way to check them. Uploading a file still works. */
#define UPDATE_PUBLIC_KEY "04302f1e1f486967cd398426a0c3745fa195aa2ff8403d493993cd0c9c0b0415e180d4fbac40efcbb2e7b3fda6d04a00607d34a8860c4cd226e45cb860eda8b72d"

#endif /* UPDATE_KEY_H_ */
