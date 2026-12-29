// Included by main.c and the host tests. The tracker upload buffer is reused
// only in radio mode: offset index [0,640), sector [640,1152), line [1152,2176).
// WC's open file remains the playlist; no FILEX or filesystem changes needed.
#define PL_MAX 64
#define PL_TITLE 33
typedef struct { u32 offset, title_offset; u16 id; } Station;
typedef char StationTableFits[(sizeof(Station) * PL_MAX <= 640) ? 1 : -1];
#define stations ((Station *)fs_buf)
#define pl_sector (fs_buf + 640)
#define pl_line ((char *)fs_buf + 1152)
u8 pl_count, pl_long, pl_cancelled;
u32 pl_pos, pl_line_offset;
char pl_pending[PL_TITLE];

u8 pl_prefix(const char *s, const char *prefix)
{
  while (*prefix) if (((u8)*s++ | 32) != (u8)*prefix++) return 0;
  return 1;
}

u8 pl_utf8(const char *s)
{
  u8 c, n;
  while (*s)
  {
    c = (u8)*s++;
    if (c < 0x80) continue;
    if (c < 0xC2 || c > 0xF4) return 0;
    n = c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
    while (n--)
    {
      if (!*s) return 2; // Valid UTF-8 prefix, cut inside its last character.
      if (((u8)*s++ & 0xC0) != 0x80) return 0;
    }
  }
  return 1;
}

// Display text is CP866. URLs are never converted. Strip controls so text
// supplied by a playlist cannot invoke WC's embedded formatting commands.
void pl_display(char *dst, const char *s, u8 limit)
{
  u8 n = 0, c, d, utf = pl_utf8(s);
  // ESP clips metadata at 56 bytes, possibly inside a UTF-8 character.
  // Keep playlist encoding detection unchanged; replace that tail only in radio.
  if (utf == 2 && limit == PL_TITLE - 1) utf = 0;
  while (*s && n < limit)
  {
    c = (u8)*s++;
    if (utf && c >= 0x80)
    {
      d = (u8)*s;
      if (d) ++s;
      if (c == 0xD0 && d >= 0x90 && d <= 0xBF) c = d - 0x10;
      else if (c == 0xD1 && d >= 0x80 && d <= 0x8F) c = d + 0x60;
      else if (c == 0xD0 && d == 0x81) c = 0xF0;
      else if (c == 0xD1 && d == 0x91) c = 0xF1;
      else
      {
        while (((u8)*s & 0xC0) == 0x80) ++s;
        c = '?';
      }
    }
    else if (c >= 0xC0) c = c < 0xF0 ? c - 0x40 : c - 0x10;
    else if (c == 0xA8) c = 0xF0;
    else if (c == 0xB8) c = 0xF1;
    else if (c >= 0x80) c = '?';
    dst[n++] = c < 32 || c == 127 ? ' ' : c;
  }
  dst[n] = 0;
}

#define pl_title(dst, s) pl_display(dst, s, PL_TITLE - 1)

void pl_rewind()
{
  wc_rewind_file();
  pl_pos = 0;
}

// A too-long line is consumed in full, but never used as a truncated URL.
u8 pl_read_line()
{
  u16 n = 0;
  u8 c;
  pl_long = 0;
  pl_line_offset = pl_pos;
  if (pl_pos >= filesize) return 0;
  while (pl_pos < filesize)
  {
    if (!(pl_pos & 511))
    {
      memset(pl_sector, 0, 512);
      wc_load512((u16)pl_sector, 1);
    }
    c = pl_sector[(u16)pl_pos & 511];
    ++pl_pos;
    if (c == '\n' || c == '\r') break;
    if (!c) { pl_long = 1; continue; }
    if (n < 1023) pl_line[n++] = c;
    else pl_long = 1;
  }
  while (n && (u8)pl_line[n-1] <= 32) --n;
  pl_line[n] = 0;
  return 1;
}

char *pl_text()
{
  char *s = pl_line;
  if (!pl_line_offset && (u8)s[0] == 0xEF &&
      (u8)s[1] == 0xBB && (u8)s[2] == 0xBF) s += 3;
  while (*s == ' ' || *s == '\t') ++s;
  return s;
}

u8 pl_url(const char *s)
{
  return pl_prefix(s, "http://") || pl_prefix(s, "https://");
}

// PLS fields are paired by their numeric ID, independent of line order.
// ID zero, overflow and malformed keys are rejected.
u16 pl_key(char **s)
{
  u16 id = 0;
  char *p = *s;
  while (*p >= '0' && *p <= '9')
  {
    if (id > 6553 || (id == 6553 && *p > '5')) return 0;
    id = id * 10 + *p++ - '0';
  }
  while (*p == ' ' || *p == '\t') ++p;
  if (*p++ != '=') return 0;
  while (*p == ' ' || *p == '\t') ++p;
  *s = p;
  return id;
}

u8 pl_index(u8 pls)
{
  char *s;
  u32 pending = 0xFFFFFFFFUL;
  u16 id;
  u8 i, j, is_file;
  pl_count = pl_cancelled = 0;
  pl_pending[0] = 0;
  pl_rewind();
  while (pl_read_line())
  {
    if (wc_key_esc()) { pl_cancelled = 1; return 0; }
    s = pl_text();
    if (pl_long) { pending = 0xFFFFFFFFUL; continue; }
    if (!*s) continue;
    if (!pls)
    {
      if (pl_prefix(s, "#extinf:"))
      {
        pending = pl_line_offset;
        continue;
      }
      if (*s == '#') continue;
      if (!pl_url(s)) { pending = 0xFFFFFFFFUL; continue; }
      if (pl_count == PL_MAX) continue;
      i = pl_count++;
      stations[i].offset = pl_line_offset;
      stations[i].id = i + 1;
      stations[i].title_offset = pending == 0xFFFFFFFFUL ? pl_line_offset : pending;
      pending = 0xFFFFFFFFUL;
    }
    else
    {
      is_file = pl_prefix(s, "file");
      if (!is_file && !pl_prefix(s, "title")) continue;
      s += is_file ? 4 : 5;
      id = pl_key(&s);
      if (!id) continue;
      for (i = 0; i < pl_count && stations[i].id != id; ++i);
      if (i == pl_count)
      {
        if (pl_count == PL_MAX) continue;
        ++pl_count;
        stations[i].id = id;
        stations[i].offset = 0xFFFFFFFFUL;
        stations[i].title_offset = 0xFFFFFFFFUL;
      }
      if (!is_file) stations[i].title_offset = pl_line_offset;
      else if (pl_url(s)) stations[i].offset = pl_line_offset;
      else stations[i].offset = 0xFFFFFFFFUL;
    }
  }
  // Drop title-only entries; order PLS by FileN, not physical line order.
  if (pls)
  {
    for (i = j = 0; i < pl_count; ++i)
      if (stations[i].offset != 0xFFFFFFFFUL) stations[j++] = stations[i];
    pl_count = j;
    for (i = 0; i < pl_count; ++i)
      for (j = i + 1; j < pl_count; ++j)
        if (stations[j].id < stations[i].id)
        {
          memcpy(pl_line, &stations[i], sizeof(Station));
          stations[i] = stations[j];
          memcpy(&stations[j], pl_line, sizeof(Station));
        }
  }
  return pl_count;
}

// Retrieve only the selected URL. The 64-entry index survives disk reads.
char *pl_seek_line(u32 target)
{
  pl_rewind();
  while ((pl_pos & ~511UL) < (target & ~511UL))
  {
    if (wc_key_esc()) { pl_cancelled = 1; return 0; }
    wc_load512((u16)pl_sector, 1);
    pl_pos += 512;
  }
  // Read the containing sector explicitly if the line starts inside it.
  if (target & 511) wc_load512((u16)pl_sector, 1);
  pl_pos = target;
  if (!pl_read_line() || pl_long) return 0;
  return pl_text();
}

char *pl_get_title(u8 index)
{
  char *s, *p;
  pl_pending[0] = 0;
  if (stations[index].title_offset == 0xFFFFFFFFUL) return pl_pending;
  s = pl_seek_line(stations[index].title_offset);
  if (!s) return pl_pending;
  if (pl_prefix(s, "#extinf:")) { p = strchr(s, ','); s = p ? p + 1 : ""; }
  else if (pl_prefix(s, "title")) { s += 5; if (!pl_key(&s)) return pl_pending; }
  pl_title(pl_pending, s);
  return pl_pending;
}

char *pl_get_url(u8 index, u8 pls)
{
  char *s = pl_seek_line(stations[index].offset);
  if (!s) return 0;
  if (pls)
  {
    if (!pl_prefix(s, "file")) return 0;
    s += 4;
    if (!pl_key(&s)) return 0;
  }
  return pl_url(s) ? s : 0;
}
