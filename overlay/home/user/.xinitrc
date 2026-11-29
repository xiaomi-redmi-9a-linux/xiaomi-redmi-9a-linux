[ -r /etc/profile.d/01-hybris-gpu.sh ] && . /etc/profile.d/01-hybris-gpu.sh
exec sxmo_dwminit.sh
