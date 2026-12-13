#pragma once
#if defined(TACTULA_TTF_BENCH) && TACTULA_TTF_BENCH
// UI-thread only. Schedules one diagnostic run after dashboard startup.
void deckTtfBenchSchedule();
#endif
