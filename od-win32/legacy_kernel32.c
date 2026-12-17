/*****************************************************************************
 Name    : legacy_kernel32.c
 Project : LegacyExtender (VS 2026 edition)
 Comment : replacements of kernel32 API's that the static CRT/STL of the
           v143 and v145 toolsets import directly, for Windows Vista/7
           compatibility.

           IMPORTANT: link this object and legacy_pointers.asm directly
		   into the project, NOT through a .lib, so it is always seen
		   before kernel32.lib.
           Works only with the static runtime (/MT); with /MD the import
           lives in msvcp140.dll and cannot be redirected.

           The functions are named Legacy<Api> so that they do not clash
           with the __declspec(dllimport) declarations in windows.h
           (defining a dllimport function makes the compiler export it,
           and the linker then writes an .exp/.lib next to the .exe).
           legacy_pointers.asm maps both __imp_<Api> and <Api> to them.

           When a new API replacement is added, a corresponding
		   function pointer must also be added in legacy_pointers.asm.
 *****************************************************************************/

#include <windows.h>
#include <intrin.h>

// SRW lock word layout (undocumented; same in Windows Vista and Windows 7)
//   bit 0    : locked
//   bit 1    : waiters queued (upper bits then point to a wait block)
//   bit 2    : waking
//   bit 3    : multiple shared owners while waiting
//   bits 4.. : shared owner count (when no waiters are queued)
#define SRWLOCK_BIT_LOCKED    ((ULONG_PTR)0x01)
#define SRWLOCK_BIT_WAITING   ((ULONG_PTR)0x02)
#define SRWLOCK_SHARED_SHIFT  4
#define SRWLOCK_SHARED_INC    ((ULONG_PTR)1 << SRWLOCK_SHARED_SHIFT)

#define PROC_UNRESOLVED       ((PVOID)(ULONG_PTR)1)

typedef BOOLEAN (WINAPI *PFN_TryAcquireSRWLock)(PSRWLOCK);
typedef VOID (WINAPI *PFN_GetSystemTimePreciseAsFileTime)(LPFILETIME);

static PVOID volatile g_pvTryAcquireSRWLockExclusive = PROC_UNRESOLVED;
static PVOID volatile g_pvTryAcquireSRWLockShared = PROC_UNRESOLVED;
static PVOID volatile g_pvGetSystemTimePreciseAsFileTime = PROC_UNRESOLVED;



/*****************************************************************************
 Name      : GetKernel32Proc
 Arguments : PVOID volatile *ppvProc - cache slot (PROC_UNRESOLVED initially)
           : LPCSTR pszProcName      - export name
 Return    : PVOID                   - real export, or NULL if not available
 Comment   : resolved once and cached; the race between threads is benign,
             as every thread stores the same value. kernel32.dll is always
             loaded, so no LoadLibrary()/FreeLibrary() per call (these
             functions are on hot lock paths).
 *****************************************************************************/

static PVOID GetKernel32Proc(PVOID volatile *ppvProc, LPCSTR pszProcName)
{
	PVOID pvProc = *ppvProc;
	if (pvProc == PROC_UNRESOLVED)
	{
		HMODULE hKernel32 = GetModuleHandle(TEXT("KERNEL32.DLL"));
		pvProc = hKernel32 ? (PVOID)GetProcAddress(hKernel32, pszProcName) : NULL;
		*ppvProc = pvProc;
	}
	return pvProc;
}

/*****************************************************************************
 Name      : LegacyTryAcquireSRWLockExclusive
 Arguments : PSRWLOCK pSRWLock -
 Return    : BOOLEAN WINAPI    -
 Comment   : Windows 7+ API. On Vista, emulated with the same atomic
             bit-test-and-set that AcquireSRWLockExclusive() uses as its
             fast path: success if the "locked" bit was clear.
 *****************************************************************************/

BOOLEAN WINAPI LegacyTryAcquireSRWLockExclusive(PSRWLOCK pSRWLock)
{
	PFN_TryAcquireSRWLock pfnTryAcquireSRWLockExclusive = (PFN_TryAcquireSRWLock)GetKernel32Proc(&g_pvTryAcquireSRWLockExclusive, "TryAcquireSRWLockExclusive");
	if (pfnTryAcquireSRWLockExclusive)
		return pfnTryAcquireSRWLockExclusive(pSRWLock);

#ifdef _WIN64
	return !_interlockedbittestandset64((LONG64 volatile *)&pSRWLock->Ptr, 0);
#else
	return !_interlockedbittestandset((LONG volatile *)&pSRWLock->Ptr, 0);
#endif
}

/*****************************************************************************
 Name      : LegacyTryAcquireSRWLockShared
 Arguments : PSRWLOCK pSRWLock -
 Return    : BOOLEAN           -
 Comment   : Windows 7+ API. On Vista, succeeds only when the lock is free
             or held shared with no queued waiters; otherwise returns FALSE
             (a try-lock is allowed to fail conservatively).
 *****************************************************************************/

BOOLEAN WINAPI LegacyTryAcquireSRWLockShared(PSRWLOCK pSRWLock)
{
	ULONG_PTR ulpOld;

	PFN_TryAcquireSRWLock pfnTryAcquireSRWLockShared = (PFN_TryAcquireSRWLock)GetKernel32Proc(&g_pvTryAcquireSRWLockShared, "TryAcquireSRWLockShared");
	if (pfnTryAcquireSRWLockShared)
		return pfnTryAcquireSRWLockShared(pSRWLock);

	ulpOld = (ULONG_PTR)pSRWLock->Ptr;
	for (;;)
	{
		ULONG_PTR ulpNew;
		ULONG_PTR ulpSeen;

		if (ulpOld == 0)
			ulpNew = SRWLOCK_SHARED_INC | SRWLOCK_BIT_LOCKED; // free -> 1 shared owner
		else if ((ulpOld & (SRWLOCK_BIT_LOCKED | SRWLOCK_BIT_WAITING)) == SRWLOCK_BIT_LOCKED &&
		         (ulpOld >> SRWLOCK_SHARED_SHIFT) != 0)
			ulpNew = ulpOld + SRWLOCK_SHARED_INC; // shared, no waiters -> +1
		else
			return FALSE; // exclusive owner or waiters queued

		ulpSeen = (ULONG_PTR)InterlockedCompareExchangePointer(&pSRWLock->Ptr, (PVOID)ulpNew, (PVOID)ulpOld);
		if (ulpSeen == ulpOld)
			return TRUE;
		ulpOld = ulpSeen;
	}
	return FALSE;
}

/*****************************************************************************
 Name      : LegacyGetSystemTimePreciseAsFileTime
 Arguments : LPFILETIME lpSystemTimeAsFileTime -
 Return    : VOID
 Comment   : Windows 8+ API (imported by the v145 STL). On Vista/7, falls
             back to GetSystemTimeAsFileTime() (timer-tick resolution).
 *****************************************************************************/

VOID WINAPI LegacyGetSystemTimePreciseAsFileTime(LPFILETIME lpSystemTimeAsFileTime)
{
	PFN_GetSystemTimePreciseAsFileTime pfnGetSystemTimePreciseAsFileTime = (PFN_GetSystemTimePreciseAsFileTime)GetKernel32Proc(&g_pvGetSystemTimePreciseAsFileTime, "GetSystemTimePreciseAsFileTime");
	if (pfnGetSystemTimePreciseAsFileTime)
		pfnGetSystemTimePreciseAsFileTime(lpSystemTimeAsFileTime);
	else
		GetSystemTimeAsFileTime(lpSystemTimeAsFileTime);
}
