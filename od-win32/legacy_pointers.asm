;
; legacy_pointers.asm
;
; Maps the kernel32 API names used by the static CRT/STL to the
; Legacy<Api> replacements in legacy_kernel32.c:
;   __imp_<Api> : import pointer (calls through __declspec(dllimport))
;   <Api>       : jump stub (direct calls), so kernel32.lib is never
;                 asked for either name
; when a new function is added there, add it here too (both sections).
;
; Assembled by ml.exe (Win32) or ml64.exe (x64): RAX is only defined
; as a register name in ml64, so IFDEF RAX selects the x64 section.
; Win32 builds linked with /SAFESEH need "Use Safe Exception Handlers = Yes".
;

IFDEF RAX

PUBLIC	__imp_TryAcquireSRWLockExclusive
PUBLIC	__imp_TryAcquireSRWLockShared
PUBLIC	__imp_GetSystemTimePreciseAsFileTime
PUBLIC	TryAcquireSRWLockExclusive
PUBLIC	TryAcquireSRWLockShared
PUBLIC	GetSystemTimePreciseAsFileTime

EXTRN	LegacyTryAcquireSRWLockExclusive:PROC
EXTRN	LegacyTryAcquireSRWLockShared:PROC
EXTRN	LegacyGetSystemTimePreciseAsFileTime:PROC

_DATA	SEGMENT
__imp_TryAcquireSRWLockExclusive DQ LegacyTryAcquireSRWLockExclusive
__imp_TryAcquireSRWLockShared DQ LegacyTryAcquireSRWLockShared
__imp_GetSystemTimePreciseAsFileTime DQ LegacyGetSystemTimePreciseAsFileTime
_DATA	ENDS

_TEXT	SEGMENT
TryAcquireSRWLockExclusive PROC
	jmp	LegacyTryAcquireSRWLockExclusive
TryAcquireSRWLockExclusive ENDP
TryAcquireSRWLockShared PROC
	jmp	LegacyTryAcquireSRWLockShared
TryAcquireSRWLockShared ENDP
GetSystemTimePreciseAsFileTime PROC
	jmp	LegacyGetSystemTimePreciseAsFileTime
GetSystemTimePreciseAsFileTime ENDP
_TEXT	ENDS

ELSE

.686P
.XMM
.MODEL	flat

PUBLIC	__imp__TryAcquireSRWLockExclusive@4
PUBLIC	__imp__TryAcquireSRWLockShared@4
PUBLIC	__imp__GetSystemTimePreciseAsFileTime@4
PUBLIC	_TryAcquireSRWLockExclusive@4
PUBLIC	_TryAcquireSRWLockShared@4
PUBLIC	_GetSystemTimePreciseAsFileTime@4

EXTRN	_LegacyTryAcquireSRWLockExclusive@4:PROC
EXTRN	_LegacyTryAcquireSRWLockShared@4:PROC
EXTRN	_LegacyGetSystemTimePreciseAsFileTime@4:PROC

_DATA	SEGMENT
__imp__TryAcquireSRWLockExclusive@4 DD FLAT:_LegacyTryAcquireSRWLockExclusive@4
__imp__TryAcquireSRWLockShared@4 DD FLAT:_LegacyTryAcquireSRWLockShared@4
__imp__GetSystemTimePreciseAsFileTime@4 DD FLAT:_LegacyGetSystemTimePreciseAsFileTime@4
_DATA	ENDS

_TEXT	SEGMENT
_TryAcquireSRWLockExclusive@4 PROC
	jmp	_LegacyTryAcquireSRWLockExclusive@4
_TryAcquireSRWLockExclusive@4 ENDP
_TryAcquireSRWLockShared@4 PROC
	jmp	_LegacyTryAcquireSRWLockShared@4
_TryAcquireSRWLockShared@4 ENDP
_GetSystemTimePreciseAsFileTime@4 PROC
	jmp	_LegacyGetSystemTimePreciseAsFileTime@4
_GetSystemTimePreciseAsFileTime@4 ENDP
_TEXT	ENDS

ENDIF

END
