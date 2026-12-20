#include "Common.h"
#include <LittleFS.h>
#include <cstring>
#include "Recent.h"

// 15 × (40 + 160) bytes = ~3 KB, small enough for the internal heap.
static char labels[RECENT_MAX][RECENT_LABEL_LEN];
static char paths[RECENT_MAX][RECENT_PATH_LEN];
static uint8_t kinds[RECENT_MAX];
static int count = 0;
static bool loaded = false;

static void recentLoad();
static void ensureLoaded()
{
  if(loaded) return;
  loaded = true;
  recentLoad();
}

static void recentLoad()
{
  count = 0;
  File f = LittleFS.open(RECENT_PATH, "r");
  if(!f) return;
  while(f.available() && count < RECENT_MAX)
  {
    String line = f.readStringUntil('\n');
    line.trim();
    if(!line.length()) continue;
    const int p1 = line.indexOf('|');
    if(p1 < 0) continue;
    const int p2 = line.indexOf('|', p1 + 1);
    if(p2 < 0) continue;
    kinds[count] = (uint8_t)line.substring(0, p1).toInt();
    strlcpy(labels[count], line.substring(p1 + 1, p2).c_str(),
            sizeof(labels[count]));
    strlcpy(paths[count], line.substring(p2 + 1).c_str(), sizeof(paths[count]));
    if(!paths[count][0]) continue;
    count++;
  }
  f.close();
}

void recentInit()
{
  loaded = true;
  recentLoad();
}

static void recentSave()
{
  File f = LittleFS.open(RECENT_PATH, "w");
  if(!f) return;
  for(int i = 0; i < count; i++)
  {
    f.printf("%u|%s|%s\n", (unsigned)kinds[i], labels[i], paths[i]);
  }
  f.close();
}

void recentAdd(int kind, const char *label, const char *path)
{
  ensureLoaded();
  if(!path || !path[0] || !label) return;

  // Same item again: just move it to the top.
  int at = -1;
  for(int i = 0; i < count; i++)
  {
    if(strncmp(paths[i], path, sizeof(paths[i])) == 0) { at = i; break; }
  }
  if(at < 0)
  {
    if(count < RECENT_MAX) count++;
    at = count - 1;
  }
  for(int i = at; i > 0; i--)
  {
    strlcpy(labels[i], labels[i - 1], sizeof(labels[i]));
    strlcpy(paths[i], paths[i - 1], sizeof(paths[i]));
    kinds[i] = kinds[i - 1];
  }
  kinds[0] = (uint8_t)kind;
  strlcpy(labels[0], label, sizeof(labels[0]));
  strlcpy(paths[0], path, sizeof(paths[0]));
  recentSave();
}

void recentClear()
{
  ensureLoaded();
  count = 0;
  LittleFS.remove(RECENT_PATH);
}

int recentCount()
{
  ensureLoaded();
  return(count);
}

const char *recentLabel(int idx)
{
  ensureLoaded();
  if(idx < 0 || idx >= count) return("");
  return(labels[idx]);
}

const char *recentPath(int idx)
{
  ensureLoaded();
  if(idx < 0 || idx >= count) return("");
  return(paths[idx]);
}

int recentKind(int idx)
{
  ensureLoaded();
  if(idx < 0 || idx >= count) return(0);
  return(kinds[idx]);
}
