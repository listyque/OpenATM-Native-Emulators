static FILE *recording;
void pollpad(void){
    int16_t input[3];
    if(fseek(recording,6L*m.vi,SEEK_SET)||fread(input,6,1,recording)!=1)abort();
    unsigned keys=(uint16_t)input[0];
    m.buttons=(keys&1?0x8000:0)|(keys&8?0x1000:0)|
        (keys&4096?2:0)|(keys&8192?1:0);
    m.stick_x=input[1]*80/32768;
    m.stick_y=-input[2]*80/32768;
}
