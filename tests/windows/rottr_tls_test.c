__declspec(thread) volatile unsigned long rottr_tls_value = 0x2a;

int main(void)
{
    return rottr_tls_value == 0x2a ? 0 : 1;
}
