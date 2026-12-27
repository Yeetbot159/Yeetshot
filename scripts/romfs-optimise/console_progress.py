"""How far an optimiser is, for the Xbox app's progress bar: `progress: 120/5600` lines, some 200 a run and the last. Only
where the app set LONGSHOT_CONSOLE (xbox/app/optimise_progress.h reads them) or the PC window LONGSHOT_PROGRESS."""
import os


def say(done, total):
    if (os.environ.get('LONGSHOT_CONSOLE') or os.environ.get('LONGSHOT_PROGRESS')) and (
            done == total or done % max(1, total // 200) == 0):
        print('progress: %d/%d' % (done, total), flush=True)
